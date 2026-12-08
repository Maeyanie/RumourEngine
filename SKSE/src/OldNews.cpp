#include "OldNews.h"
#include "Database.h"
#include "Ini.h"
#include "Mills.h"
#include "Rumours.h"
#include "Session.h"
#include "Settings.h"
#include "Text.h"

#include <nlohmann/json.hpp>
#include <sqlite3.h>

namespace RumourEngine::OldNews {

    namespace {

        using json = nlohmann::json;

        constexpr const char* kSource = "RumourEngine";
        constexpr double      kWide = 0.8;   // notability, by default, of old news across Skyrim
        constexpr double      kLocal = 0.6;  // and of a town's or a hold's

        std::mutex g_lock;
        bool       g_done = false;  // brought in line with the files, this load

        struct Entry {
            std::string id, where, text, plugin, file;
            double      notability = -1.0;
        };

        /** What the save last told of an entry, to know when it has changed. FNV-1a, 64 bits. */
        std::string Hash(const Entry& e) {
            std::uint64_t h = 0xcbf29ce484222325ull;
            for (const auto& part : { e.where, std::string("\n"), e.text, std::string("\n"), fmt::format("{:.3f}", e.notability) }) {
                for (unsigned char c : part) {
                    h ^= c;
                    h *= 0x100000001b3ull;
                }
            }
            return fmt::format("{:016x}", h);
        }

        /** A place name as compared: lowercased, without a leading "the". */
        std::string Norm(std::string s) {
            s = Ini::Lower(Ini::Trim(s));
            if (s.starts_with("the ")) s.erase(0, 4);
            return s;
        }

        /** The mills a `where` names: a hold's towns and their groups, else a town's; "Skyrim" for
         *  everywhere. Names it can't find go in `unknown`. */
        std::vector<std::string> Resolve(const Mills::MillSet& set, const std::string& where, bool& everywhere, std::string& unknown) {
            std::vector<std::string> out;
            everywhere = false;
            std::size_t at = 0;
            while (at <= where.size()) {
                auto end = where.find_first_of(",;", at);
                if (end == std::string::npos) end = where.size();
                const auto raw = Ini::Trim(where.substr(at, end - at));
                const auto name = Norm(raw);
                at = end + 1;
                if (name.empty()) continue;
                if (name == "skyrim") {
                    everywhere = true;
                    continue;
                }
                // A hold by its name, else a town by its own, else a hold named without "Hold"
                // ("Whiterun" for Whiterun Hold, where no town is called that).
                auto bare = [](std::string n) { return n.ends_with(" hold") ? n.substr(0, n.size() - 5) : n; };
                bool found = false;
                auto holds = [&](bool loose) {
                    for (const auto& [hold, holdName] : set.holdNames) {
                        if ((loose ? bare(Norm(holdName)) : Norm(holdName)) != (loose ? bare(name) : name)) continue;
                        for (const auto& m : set.mills) {
                            if (m.hold == hold && m.kind != Mills::Kind::Institution) out.push_back(m.id);
                        }
                        found = true;
                    }
                };
                holds(false);
                if (!found) {
                    for (const auto& m : set.mills) {
                        if (m.kind != Mills::Kind::Institution && Norm(m.placeName) == name) {
                            out.push_back(m.id);
                            found = true;
                        }
                    }
                }
                if (!found) holds(true);
                if (!found) unknown += (unknown.empty() ? "" : ", ") + raw;
            }
            std::sort(out.begin(), out.end());
            out.erase(std::unique(out.begin(), out.end()), out.end());
            return out;
        }

        std::map<std::string, std::string> Stored() {
            std::map<std::string, std::string> out;
            Database::With([&](sqlite3* db) {
                sqlite3_stmt* st = nullptr;
                if (sqlite3_prepare_v2(db, "SELECT key, value FROM meta WHERE key LIKE 'oldnews:%';", -1, &st, nullptr) != SQLITE_OK) return;
                while (sqlite3_step(st) == SQLITE_ROW) {
                    const auto* k = reinterpret_cast<const char*>(sqlite3_column_text(st, 0));
                    const auto* v = reinterpret_cast<const char*>(sqlite3_column_text(st, 1));
                    if (k && v) out[std::string(k).substr(8)] = v;
                }
                sqlite3_finalize(st);
            });
            return out;
        }

        void Remember(const std::string& id, const std::string* hash) {
            Database::With([&](sqlite3* db) {
                sqlite3_stmt* st = nullptr;
                const char*   sql = hash ? "INSERT INTO meta(key, value) VALUES(?, ?) ON CONFLICT(key) DO UPDATE SET value = excluded.value;"
                                         : "DELETE FROM meta WHERE key = ?;";
                if (sqlite3_prepare_v2(db, sql, -1, &st, nullptr) != SQLITE_OK) return;
                const auto key = "oldnews:" + id;
                sqlite3_bind_text(st, 1, key.c_str(), -1, SQLITE_TRANSIENT);
                if (hash) sqlite3_bind_text(st, 2, hash->c_str(), -1, SQLITE_TRANSIENT);
                sqlite3_step(st);
                sqlite3_finalize(st);
            });
        }
    }

    void Reset() {
        std::lock_guard lk(g_lock);
        g_done = false;
    }

    void Pump() {
        {
            std::lock_guard lk(g_lock);
            if (g_done) return;
        }
        if (!Session::IsReady()) return;
        const auto set = Mills::Current();
        if (!set) return;
        {
            std::lock_guard lk(g_lock);
            g_done = true;
        }
        const auto ini = Ini::Read("oldnews");
        auto       stored = Stored();
        if (ini.names.empty() && stored.empty()) return;
        if (!Settings::PromoteEnabled()) {
            logger::info("Old news: {} file(s) of it, but promotion to world knowledge is off, and old news is world knowledge", ini.names.size());
            return;
        }

        auto*                 handler = RE::TESDataHandler::GetSingleton();
        std::set<std::string> present;
        int                   told = 0, same = 0, noPlugin = 0, bad = 0;
        for (const auto& [section, lines] : ini.sections) {
            Entry e;
            e.id = section;
            for (const auto& l : Ini::Keyed(ini, section)) {
                e.file = l.file;
                if (l.key == "where") e.where = l.value;
                else if (l.key == "text") e.text = l.value;
                else if (l.key == "plugin") e.plugin = l.value;
                else if (l.key == "notability") e.notability = std::clamp(std::atof(l.value.c_str()), 0.1, 1.0);
                else logger::warn("Old news: [{}] in {}: {} isn't where, text, plugin or notability", e.id, l.file, l.key);
            }
            if (e.text.empty()) {
                logger::warn("Old news: [{}] in {} has no text", e.id, e.file);
                ++bad;
                continue;
            }
            if (!e.plugin.empty() && (!handler || !handler->LookupModByName(e.plugin))) {
                ++noPlugin;  // and if it was told before, it's taken back below
                continue;
            }
            bool        everywhere = false;
            std::string unknown;
            auto        mills = Resolve(*set, e.where.empty() ? std::string("Skyrim") : e.where, everywhere, unknown);
            if (!unknown.empty()) logger::warn("Old news: [{}] in {}: no hold or town called {}", e.id, e.file, unknown);
            if (!everywhere && mills.empty()) {
                ++bad;
                continue;
            }
            present.insert(e.id);
            const auto hash = Hash(e);
            if (auto s = stored.find(e.id); s != stored.end() && s->second == hash) {
                ++same;
                continue;
            }
            if (everywhere) {
                // Every mill has it, so where it starts from hardly matters.
                mills.clear();
                for (const auto& m : set->mills) {
                    if (m.kind != Mills::Kind::Institution) {
                        mills.push_back(m.id);
                        break;
                    }
                }
            }
            const double notability = e.notability > 0.0 ? e.notability : everywhere ? kWide : kLocal;
            const json   request = { { "source", kSource },
                                     { "key", "lore:" + e.id },
                                     { "text", e.text },
                                     { "origin", { { "mills", mills } } },
                                     { "notability", notability },
                                     { "scope", everywhere ? "proclaimed" : "local" },
                                     { "retell", false },
                                     { "happened", 0.0 },  // as far back as it goes, a month
                                     { "fresh_days", 0.5 },
                                     { "topics", json::array({ "old_news", "lore" }) },
                                     { "promote", "always" } };
            std::string error;
            const auto  rid = Rumours::Add(Text::Dump(request), error);
            if (!rid) {
                logger::warn("Old news: [{}] in {} couldn't be told ({})", e.id, e.file, error);
                ++bad;
                continue;
            }
            Remember(e.id, &hash);
            ++told;
            logger::info("Old news: [{}] from {} is rumour #{}, known {} long since: {}", e.id, e.file, rid,
                         everywhere ? std::string("across Skyrim") : "in " + e.where, e.text.substr(0, 120));
        }
        // Taken out of the files, or its plugin is gone: what people knew of it goes with it.
        int gone = 0;
        for (const auto& [id, hash] : stored) {
            if (present.contains(id)) continue;
            Rumours::Forget(kSource, "lore:" + id);
            Remember(id, nullptr);
            ++gone;
            logger::info("Old news: [{}] is in no file now, so what people knew of it is taken back", id);
        }
        logger::info("Old news: {} entr{} in {} file(s): {} told now, {} as before, {} left out for a plugin that isn't loaded, {} taken back{}",
                     told + same + noPlugin + bad, told + same + noPlugin + bad == 1 ? "y" : "ies", ini.names.size(), told, same, noPlugin, gone,
                     bad ? fmt::format(", {} with a problem (above)", bad) : std::string{});
    }
}
