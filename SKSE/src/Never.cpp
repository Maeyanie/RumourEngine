#include "Never.h"
#include "Database.h"
#include "Ini.h"
#include "Mills.h"
#include "Rumours.h"
#include "SkyrimNet.h"
#include "Text.h"

#include <nlohmann/json.hpp>
#include <sqlite3.h>

#include <charconv>

namespace RumourEngine::Never {

    namespace {
        using json = nlohmann::json;
        using Ini::Lower;
        using Ini::Trim;

        constexpr int kArgumentsApi = 18;  // SkyrimNet's first with a decorator of several arguments

        struct Rules {
            std::unordered_map<std::string, unsigned> people;    // lowercased name or NPC editor ID
            std::unordered_map<std::string, unsigned> factions;  // lowercased editor ID
            std::unordered_map<RE::FormID, unsigned>  factionForms;  // the same, those in the load order
            std::unordered_map<std::string, unsigned> groups;    // lowercased name
            bool Empty() const { return people.empty() && factions.empty() && groups.empty(); }
        };

        std::mutex                                                g_lock;
        std::shared_ptr<const Rules>                              g_rules;
        std::unordered_map<RE::FormID, unsigned>                  g_seen;    // their name and factions, when last looked at
        std::unordered_map<RE::FormID, unsigned>                  g_grouped; // their groups
        std::unordered_map<std::uint64_t, std::vector<std::string>> g_groups;  // by UUID, as SkyrimNet names them
        std::unordered_set<std::uint64_t>                         g_unsaved;
        std::atomic<std::uint64_t>                                g_version = 0;

        std::shared_ptr<const Rules> RulesNow() {
            std::lock_guard lk(g_lock);
            return g_rules;
        }

        unsigned Of(const std::unordered_map<std::string, unsigned>& map, const std::string& key) {
            if (key.empty()) return 0;
            auto it = map.find(Lower(key));
            return it != map.end() ? it->second : 0;
        }

        /** "start, know, tell" as bits; 0 when none of it makes sense. */
        unsigned ParseWhat(const Ini::Entry& e) {
            unsigned         out = 0;
            std::string_view rest = e.value;
            while (!rest.empty()) {
                const auto comma = rest.find(',');
                const auto word = Lower(Trim(rest.substr(0, comma)));
                if (word == "start") out |= kStart;
                else if (word == "know") out |= kKnow;
                else if (word == "tell") out |= kTell;
                else if (!word.empty()) logger::warn("Never: {} [Never] {}: \"{}\" isn't start, know or tell", e.file, e.key, word);
                rest = comma == std::string_view::npos ? std::string_view{} : rest.substr(comma + 1);
            }
            return out;
        }

        std::shared_ptr<const Rules> ReadRules() {
            auto        r = std::make_shared<Rules>();
            const auto  ini = Ini::Read("gossips");
            std::string absent;
            for (const auto& e : Ini::Keyed(ini, "never")) {
                const unsigned what = ParseWhat(e);
                if (!what) continue;
                // A colon in a name that isn't one of these is part of the name.
                if (e.key.starts_with("faction:")) {
                    const auto id = Trim(std::string_view(e.key).substr(8));
                    if (id.empty()) continue;
                    r->factions[id] = what;
                    if (const auto form = Mills::FactionNamed(id)) r->factionForms[form] = what;
                    else absent += (absent.empty() ? "" : ", ") + id;
                } else if (e.key.starts_with("group:")) {
                    if (const auto name = Trim(std::string_view(e.key).substr(6)); !name.empty()) r->groups[name] = what;
                } else {
                    r->people[e.key] = what;
                }
            }
            if (!r->Empty()) {
                logger::info("Never: read {} line(s) for people, {} for factions, {} for SkyrimNet's NPC groups", r->people.size(),
                             r->factions.size(), r->groups.size());
            }
            if (!absent.empty()) logger::warn("Never: factions not in the load order: {}", absent);
            if (!r->groups.empty() && SkyrimNet::Version() < kArgumentsApi) {
                logger::warn("Never: the lines for NPC groups do nothing: they need SkyrimNet 1.4.2 or later (API v{}, and this is v{})",
                             kArgumentsApi, SkyrimNet::Version());
            }
            return r;
        }

        /** The person's own key, when they're named and so kept by their base form; else 0. */
        RE::FormID NamedKey(const Mills::MillSet* set, RE::FormID base) { return set && base && set->persons.contains(base) ? base : 0; }

        unsigned MaskOf(const Rules& rules, const std::vector<std::string>& groups) {
            unsigned out = 0;
            for (const auto& g : groups) out |= Of(rules.groups, Trim(g));
            return out;
        }

        /** Set someone's bits in one of the maps, under both their forms. Call with g_lock held. */
        void Put(std::unordered_map<RE::FormID, unsigned>& map, RE::FormID ref, RE::FormID key, unsigned mask) {
            for (const auto f : { ref, key }) {
                if (!f) continue;
                auto [it, fresh] = map.try_emplace(f, mask);
                if (fresh ? mask != 0 : it->second != mask) g_version.fetch_add(1);
                it->second = mask;
            }
        }
    }

    void Load() {
        auto rules = ReadRules();
        std::unordered_map<std::uint64_t, std::vector<std::string>> groups;
        std::unordered_map<RE::FormID, unsigned>                    grouped;
        Database::With([&](sqlite3* db) {
            sqlite3_stmt* st = nullptr;
            if (sqlite3_prepare_v2(db, "SELECT actor, names FROM npc_groups;", -1, &st, nullptr) != SQLITE_OK) return;
            while (sqlite3_step(st) == SQLITE_ROW) {
                const auto* actor = reinterpret_cast<const char*>(sqlite3_column_text(st, 0));
                const auto* names = reinterpret_cast<const char*>(sqlite3_column_text(st, 1));
                if (!actor || !names) continue;
                std::uint64_t          uuid = 0;
                const std::string_view a(actor);
                if (std::from_chars(a.data(), a.data() + a.size(), uuid).ec != std::errc{} || !uuid) continue;
                const auto j = json::parse(names, nullptr, false);
                if (!j.is_array()) continue;
                auto& list = groups[uuid];
                for (const auto& n : j) {
                    if (n.is_string()) list.push_back(n.get<std::string>());
                }
            }
            sqlite3_finalize(st);
        });
        if (!rules->groups.empty()) {
            const auto set = Mills::Current();
            for (const auto& [uuid, names] : groups) {
                const unsigned mask = MaskOf(*rules, names);
                const auto     ref = mask ? SkyrimNet::FormOf(uuid) : 0;
                if (!ref) continue;
                grouped[ref] = mask;
                if (!set) continue;
                if (auto it = set->baseOfRef.find(ref); it != set->baseOfRef.end()) {
                    if (const auto key = NamedKey(set.get(), it->second)) grouped[key] = mask;
                }
            }
        }
        std::lock_guard lk(g_lock);
        g_rules = std::move(rules);
        g_groups = std::move(groups);
        g_grouped = std::move(grouped);
        g_seen.clear();
        g_unsaved.clear();
        g_version.fetch_add(1);
    }

    void Reset() {
        std::lock_guard lk(g_lock);
        g_rules.reset();
        g_groups.clear();
        g_grouped.clear();
        g_seen.clear();
        g_unsaved.clear();
        g_version.fetch_add(1);
    }

    bool Any() {
        const auto rules = RulesNow();
        return rules && !rules->Empty();
    }

    bool WantsGroups() {
        const auto rules = RulesNow();
        return rules && !rules->groups.empty() && SkyrimNet::Version() >= kArgumentsApi;
    }

    unsigned For(RE::FormID ref, RE::FormID base) {
        const auto rules = RulesNow();
        if (!rules || rules->Empty()) return 0;
        const auto set = Mills::Current();
        const auto key = NamedKey(set.get(), base);
        unsigned   out = 0;
        bool       seen = false;
        {
            std::lock_guard lk(g_lock);
            for (const auto f : { ref, key }) {
                if (!f) continue;
                if (auto it = g_seen.find(f); it != g_seen.end() && !seen) {
                    out |= it->second;
                    seen = true;
                }
                if (auto it = g_grouped.find(f); it != g_grouped.end()) out |= it->second;
            }
        }
        const Mills::Person* p = nullptr;
        if (set) {
            if (auto it = set->persons.find(ref); it != set->persons.end()) p = &it->second;
            else if (key) p = &set->persons.at(key);
        }
        if (p) {
            out |= Of(rules->people, p->editorID) | Of(rules->people, p->name);
            if (!seen) {
                for (const auto& f : p->factions) out |= Of(rules->factions, f);
            }
        }
        return out & kKnow ? out | kTell : out;
    }

    void Look(RE::Actor* actor) {
        const auto rules = RulesNow();
        if (!actor || actor->IsPlayerRef() || !rules || (rules->people.empty() && rules->factionForms.empty())) return;
        const auto* base = actor->GetActorBase();
        unsigned    mask = Of(rules->people, Text::FromGame(actor->GetDisplayFullName()));
        if (base) mask |= Of(rules->people, Text::FromGame(base->GetName()));
        if (!rules->factionForms.empty()) {
            // The base's factions come first and the reference's own changes after, so theirs win;
            // a rank below 0 is out of it.
            std::unordered_map<RE::FormID, int> ranks;
            actor->VisitFactions([&](RE::TESFaction* f, std::int8_t rank) {
                if (f && rules->factionForms.contains(f->GetFormID())) ranks[f->GetFormID()] = rank;
                return false;
            });
            for (const auto& [id, rank] : ranks) {
                if (rank >= 0) mask |= rules->factionForms.at(id);
            }
        }
        const auto      set = Mills::Current();
        const auto      key = NamedKey(set.get(), base ? base->GetFormID() : 0);
        std::lock_guard lk(g_lock);
        if (g_rules != rules) return;  // another save's by now
        Put(g_seen, actor->GetFormID(), key, mask);
    }

    void NoteGroups(std::uint64_t uuid, const std::vector<std::string>& groups) {
        const auto rules = RulesNow();
        if (!uuid || !rules) return;
        {
            std::lock_guard lk(g_lock);
            auto            it = g_groups.find(uuid);
            if (it != g_groups.end() ? it->second == groups : groups.empty()) return;  // as we had it
        }
        const auto set = Mills::Current();
        const auto ref = SkyrimNet::FormOf(uuid);
        RE::FormID key = 0;
        if (set && ref) {
            if (auto b = set->baseOfRef.find(ref); b != set->baseOfRef.end()) key = NamedKey(set.get(), b->second);
        }
        const unsigned mask = MaskOf(*rules, groups);
        {
            std::lock_guard lk(g_lock);
            if (g_rules != rules) return;
            g_groups[uuid] = groups;
            g_unsaved.insert(uuid);
            Put(g_grouped, ref, key, mask);
        }
        if (mask) {
            std::string names;
            for (const auto& g : groups) names += (names.empty() ? "" : ", ") + g;
            logger::info("Never: {} ({:08X}) is in SkyrimNet's group(s) {}", set && key ? set->persons.at(key).name : std::string("someone"), ref,
                         names);
        }
    }

    void Pump() {
        std::vector<std::pair<std::uint64_t, std::vector<std::string>>> rows;
        {
            std::lock_guard lk(g_lock);
            for (const auto uuid : g_unsaved) {
                if (auto it = g_groups.find(uuid); it != g_groups.end()) rows.emplace_back(uuid, it->second);
            }
            g_unsaved.clear();
        }
        if (rows.empty()) return;
        const double now = Rumours::Now();
        Database::With([&](sqlite3* db) {
            for (const auto& [uuid, names] : rows) {
                sqlite3_stmt* st = nullptr;
                if (sqlite3_prepare_v2(db, "INSERT OR REPLACE INTO npc_groups(actor, names, game_time) VALUES(?,?,?);", -1, &st, nullptr) !=
                    SQLITE_OK) {
                    logger::error("Never: {}", sqlite3_errmsg(db));
                    return;
                }
                const auto actor = std::to_string(uuid);
                const auto text = Text::Dump(json(names));
                sqlite3_bind_text(st, 1, actor.c_str(), -1, SQLITE_TRANSIENT);
                sqlite3_bind_text(st, 2, text.c_str(), -1, SQLITE_TRANSIENT);
                sqlite3_bind_double(st, 3, now);
                if (sqlite3_step(st) != SQLITE_DONE) logger::error("Never: {}", sqlite3_errmsg(db));
                sqlite3_finalize(st);
            }
        });
    }

    std::uint64_t Version() { return g_version.load(); }
}
