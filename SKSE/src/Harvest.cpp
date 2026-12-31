#include "Harvest.h"
#include "Database.h"
#include "Delivery.h"
#include "Mills.h"
#include "Never.h"
#include "Placements.h"
#include "Retell.h"
#include "Rumours.h"
#include "Session.h"
#include "Settings.h"
#include "SkyrimNet.h"
#include "Wording.h"
#include "Text.h"

#include <nlohmann/json.hpp>
#include <sqlite3.h>

#include <cctype>
#include <map>
#include <chrono>
#include <condition_variable>
#include <regex>
#include <set>
#include <sstream>
#include <unordered_set>

namespace RumourEngine::Harvest {

    namespace {

        using json = nlohmann::json;
        using Clock = std::chrono::steady_clock;

        constexpr const char* kScreenTemplate = "rumourengine/screen_memories";
        constexpr const char* kScreenPrompt = "rumour_screen";  // the chat fallback, and its variant
        constexpr const char* kSeedPrompt = "rumour_seed";      // the prompt, and its variant
        constexpr int         kEngagementMax = 100;
        constexpr std::size_t kMaxKnown = 6;     // live rumours offered as "the same talk"
        constexpr std::size_t kMaxSubjects = 16;  // people the writer is given for a memory: a busy tavern's worth
        constexpr int         kMaxAttempts = 3;  // failed screenings or seeds of a memory, then it is dropped
        constexpr RE::FormID  kPlayer = 0x14;
        // A memory RumourEngine wrote (someone remembering they told it), never harvested back.
        constexpr const char* kOwnTag = "rumourengine";
        constexpr float       kToldImportance = 0.5f;  // level with what it competes with, below the event itself
        // One person's memories this close together are one happening: a long fight leaves several,
        // with no event of SkyrimNet's in common.
        constexpr double kSameStretchDays = 2.0 / 24.0;

        struct Memory {
            std::int64_t               id = 0;
            std::string                text;
            double                     importance = 0.0;
            std::vector<std::int64_t>  events;   // SkyrimNet's related_event_ids: shared by every witness
            std::vector<std::uint64_t> related;  // UUIDs of the others it involves
            double                     day = -1.0;  // when it was formed; below 0 if SkyrimNet didn't say
            // A catch-up's other memories from the same stretch of time, which go where this one does.
            std::vector<std::pair<std::int64_t, double>> stretchIds;
            std::vector<std::string>                     stretchTexts;

            bool Near(double d) const {
                if (d < 0.0 || day < 0.0) return false;
                if (std::abs(d - day) <= kSameStretchDays) return true;
                for (const auto& [id, t] : stretchIds) {
                    if (std::abs(d - t) <= kSameStretchDays) return true;
                }
                return false;
            }
        };

        /** Someone with new memories, and what screening needs to know of them. */
        struct Person {
            RE::FormID                                        form = 0;
            std::uint64_t                                     uuid = 0;
            std::string                                       name;
            std::vector<std::string>                          mills;  // home first
            double                                            gossip = 0.0;
            std::vector<Memory>                               memories;  // m1, m2, ...
            std::vector<std::pair<std::int32_t, std::string>> known;     // r1, r2, ...: talk they could mean
            bool                                              back = false;  // a dismissed follower's time away
        };

        struct Verdict {
            double      spread = -1.0;  // p(would pass it on); below 0 when unanswered
            bool        everything = false;  // would tell the private details too; else only the gist
            double      interest = 0.0;  // 1 to 5, the expected level
            std::string same = "new";   // new, r<i> or m<j>
        };

        /** A memory screening accepted, waiting to be written as a rumour. */
        struct Accepted {
            Person                    who;  // its memories and known talk left empty
            Memory                    m;
            double                    interest = 0.0;
            double                    spread = 0.0;
            bool                      everything = false;
            std::vector<std::int64_t> alsoIds;  // other witnesses' memories of the same happening, folded in
            std::vector<std::pair<std::int64_t, double>> ownIds;     // their own other memories of it, and when
            std::vector<std::string>                     alsoTexts;  // those memories, for the writer
            std::vector<std::pair<RE::FormID, std::vector<std::string>>> witnesses;  // others who saw it, and their mills
            int                       attempts = 0;
        };

        struct ScreenResult {
            unsigned                                      gen = 0;
            Person                                        who;
            std::optional<std::map<std::string, Verdict>> verdicts;  // by memory key; empty when it failed
            std::string                                   error;
            bool                                          noRoute = false;
        };

        struct SeedResult {
            unsigned                             gen = 0;
            std::vector<Accepted>                batch;
            std::vector<std::vector<RE::FormID>> subjects;  // per memory: s1, s2, ...
            std::optional<std::string>           text;
            std::string                          error;
        };

        std::mutex                                     g_lock;
        std::atomic<unsigned>                          g_generation = 0;
        std::unordered_set<std::int64_t>               g_screened;     // memory ids, and those waiting to be seeded
        // What each rumour is of: the events behind the memories it was written from, and when its teller
        // formed them (for kSameStretchDays). Only those. A memory matched to it later covers a stretch of
        // time of its own, and if that counted too, the next would match what lay near it, and the next: a
        // day at home and at the tavern became one "happening", with the whole tavern as its witnesses.
        std::unordered_map<std::int64_t, std::int32_t> g_eventRumour;  // SkyrimNet event id -> the rumour it became
        std::unordered_map<std::uint64_t, std::vector<std::pair<std::int32_t, double>>> g_ownerRumours;
        std::map<std::int64_t, int>                    g_failures;
        double                                         g_lastSweep = -1.0;
        int                                            g_screening = 0;  // screening calls out
        bool                                           g_seeding = false;
        bool                                           g_noRoute = false;  // no decision provider: screen by chat
        Clock::time_point                              g_seedRetryAt{};
        std::vector<Accepted>                          g_accepted;
        std::vector<ScreenResult>                      g_screenResults;
        std::vector<SeedResult>                        g_seedResults;
        bool                                           g_rowLogged = false;
        bool                                           g_engagementLogged = false;
        bool                                           g_decisionLogged = false;

        // ---- Small things ----

        std::string OneLine(std::string_view s) {
            std::string out;
            bool        space = false;
            for (char c : s) {
                if (c == '\n' || c == '\r' || c == '\t' || c == ' ') {
                    space = !out.empty();
                    continue;
                }
                if (space) out += ' ';
                space = false;
                out += c;
            }
            return out;
        }

        std::string Trim(std::string_view s) {
            while (!s.empty() && std::isspace(static_cast<unsigned char>(s.front()))) s.remove_prefix(1);
            while (!s.empty() && std::isspace(static_cast<unsigned char>(s.back()))) s.remove_suffix(1);
            return std::string(s);
        }

        std::string Lower(std::string s) {
            for (auto& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
            return s;
        }

        std::string Key(char c, std::size_t i) { return std::string(1, c) + std::to_string(i + 1); }

        /** Index from a key like "m3" or "r2", or nullopt. */
        std::optional<std::size_t> IndexOf(const std::string& key, char c) {
            if (key.size() < 2 || std::tolower(static_cast<unsigned char>(key[0])) != c) return std::nullopt;
            std::size_t n = 0;
            for (std::size_t i = 1; i < key.size(); ++i) {
                if (!std::isdigit(static_cast<unsigned char>(key[i]))) return std::nullopt;
                n = n * 10 + (key[i] - '0');
            }
            if (n == 0) return std::nullopt;
            return n - 1;
        }

        std::string NameOf(RE::FormID form) {
            auto* f = form ? RE::TESForm::LookupByID(form) : nullptr;
            if (!f) return "";
            if (auto* a = f->As<RE::Actor>()) {
                return Text::FromGame(a->GetDisplayFullName());
            }
            if (auto* npc = f->As<RE::TESNPC>()) {
                return Text::FromGame(npc->GetName());
            }
            return "";
        }

        /** How much of a gossip, in words, for the screening prompt. */
        std::string GossipWords(double g) {
            if (g < 0.3) return "Keeps to themselves, and rarely passes anything on.";
            if (g < 0.5) return "Will pass on news when it comes up.";
            if (g < 0.7) return "Enjoys a bit of gossip.";
            return "An incorrigible gossip, who passes on everything.";
        }

        /** How much of a gossip someone is, 0 to 1. `base` is their base form if `form` is a reference, else 0. */
        double GossipOf(const Mills::MillSet& set, RE::FormID form, RE::FormID base) {
            if (base) return Delivery::GossipScore(form, base);
            if (auto p = set.persons.find(form); p != set.persons.end()) return Delivery::GossipScoreOf(p->second);
            return 0.5;
        }

        /** What the game itself knows of someone, read on the main thread. */
        struct Live {
            bool                     dead = false;
            bool                     following = false;  // in the player's company
            RE::FormID               base = 0;           // their base form, when they're a reference
            std::string              name;
            std::vector<std::string> mills;  // home first
        };

        /** Someone to look at: their form, and another they may live under (0 for none). */
        struct Whom {
            RE::FormID form = 0, other = 0;
        };

        /** Ask the game about these people, in their order, and wait for the answer: a frame or so, or
         *  as long as the game is stopped. Its data is only whole on its main thread. As a save loads,
         *  faction lists and the like are rebuilt under any other thread's feet, and reading someone's
         *  factions from here crashed the game. Nothing if the save has closed meanwhile. Worker thread,
         *  holding no lock. */
        std::optional<std::vector<Live>> Look(unsigned gen, std::vector<Whom> people) {
            struct Answer {
                std::mutex                       lock;
                std::condition_variable          ready;
                std::optional<std::vector<Live>> found;
            };
            auto* task = SKSE::GetTaskInterface();
            if (!task || gen != g_generation) return std::nullopt;
            auto answer = std::make_shared<Answer>();
            task->AddTask([gen, answer, people = std::move(people)]() {
                // A save closes on this thread too, so once it's seen to be open it stays so to the end.
                if (gen != g_generation || !Session::IsReady()) return;
                const auto        set = Mills::Current();
                std::vector<Live> found(people.size());
                for (std::size_t i = 0; i < people.size(); ++i) {
                    const auto& who = people[i];
                    auto&       l = found[i];
                    l.name = NameOf(who.form);
                    auto* actor = RE::TESForm::LookupByID<RE::Actor>(who.form);
                    if (actor) {
                        l.dead = actor->IsDead();
                        l.following = Delivery::InPlayersCompany(actor);
                        if (const auto* base = actor->GetActorBase()) l.base = base->GetFormID();
                        Never::Look(actor);
                    }
                    if (!set) continue;
                    l.mills = actor ? set->MillsFor(actor) : set->MillsFor(who.form);
                    if (l.mills.empty() && who.other && who.other != who.form) l.mills = set->MillsFor(who.other);
                }
                std::lock_guard lk(answer->lock);
                answer->found = std::move(found);
                answer->ready.notify_all();
            });
            std::unique_lock lk(answer->lock);
            while (!answer->found) {
                answer->ready.wait_for(lk, std::chrono::milliseconds(250));
                if (gen != g_generation || !Session::IsReady()) return std::nullopt;
            }
            return std::move(answer->found);
        }

        /** Notability from how much a room would care: 3 is town talk, 5 gets round its hold and
         *  sometimes further. Big news, a march on a town, comes from callers, not from memories. */
        double NotabilityOf(double interest) { return std::clamp(0.05 + 0.1 * interest, 0.0, 1.0); }

        template <class T>
        std::vector<T> Numbers(const json& row, const char* field) {
            std::vector<T> out;
            auto           it = row.find(field);
            if (it == row.end()) return out;
            const json* arr = &*it;
            json        parsed;
            if (it->is_string()) {  // some builds hand JSON columns back as text
                parsed = json::parse(it->get<std::string>(), nullptr, false);
                arr = &parsed;
            }
            if (!arr->is_array()) return out;
            for (const auto& v : *arr) {
                if (v.is_number_unsigned()) out.push_back(static_cast<T>(v.get<std::uint64_t>()));
                else if (v.is_number_integer()) out.push_back(static_cast<T>(v.get<std::int64_t>()));
                else if (v.is_string()) {
                    try {
                        out.push_back(static_cast<T>(std::stoull(v.get<std::string>())));
                    } catch (...) {
                    }
                }
            }
            return out;
        }

        // ---- The database ----

        void MarkScreened(std::int64_t memory, const char* verdict, std::int32_t rumour, std::uint64_t actor,
                          const std::vector<std::int64_t>& events, const std::string& detail, double now, double memoryDay = -1.0) {
            Database::With([&](sqlite3* db) {
                sqlite3_stmt* st = nullptr;
                if (sqlite3_prepare_v2(db,
                                       "INSERT OR REPLACE INTO screened(memory_id, verdict, rumour_id, actor, events, detail, game_time, "
                                       "memory_day) VALUES(?,?,?,?,?,?,?,?);",
                                       -1, &st, nullptr) != SQLITE_OK) {
                    logger::error("Harvest: {}", sqlite3_errmsg(db));
                    return;
                }
                const auto eventsJson = Text::Dump(json(events));
                const auto actorText = actor ? std::to_string(actor) : std::string{};
                sqlite3_bind_int64(st, 1, memory);
                sqlite3_bind_text(st, 2, verdict, -1, SQLITE_TRANSIENT);
                if (rumour) sqlite3_bind_int(st, 3, rumour);
                else sqlite3_bind_null(st, 3);
                sqlite3_bind_text(st, 4, actorText.c_str(), -1, SQLITE_TRANSIENT);
                sqlite3_bind_text(st, 5, eventsJson.c_str(), -1, SQLITE_TRANSIENT);
                sqlite3_bind_text(st, 6, detail.c_str(), -1, SQLITE_TRANSIENT);
                sqlite3_bind_double(st, 7, now);
                if (memoryDay >= 0.0) sqlite3_bind_double(st, 8, memoryDay);
                else sqlite3_bind_null(st, 8);
                if (sqlite3_step(st) != SQLITE_DONE) logger::error("Harvest: {}", sqlite3_errmsg(db));
                sqlite3_finalize(st);
            });
            std::lock_guard lk(g_lock);
            g_screened.insert(memory);
            g_failures.erase(memory);
            if (!rumour) return;
            const bool source = std::string_view(verdict) == "seeded";
            if (source) {
                for (auto e : events) g_eventRumour[e] = rumour;
            }
            // Its teller's other memories of it, folded in at the writing, have their events with the first's.
            const bool folded = std::string_view(verdict) == "same_event" && events.empty();
            if ((source || folded) && actor && memoryDay >= 0.0) g_ownerRumours[actor].emplace_back(rumour, memoryDay);
        }

        /** The memories folded into an accepted one: other witnesses' and the person's own. */
        void MarkFolded(const Accepted& a, const char* verdict, std::int32_t rumour, const std::string& detail, double now) {
            for (auto id : a.alsoIds) MarkScreened(id, verdict, rumour, 0, {}, detail, now);
            for (const auto& [id, day] : a.ownIds) MarkScreened(id, verdict, rumour, a.who.uuid, {}, detail, now, day);
        }

        /** A screened memory, and the others from its stretch of time that came with it. */
        void MarkWithStretch(const Memory& m, const char* verdict, std::int32_t rumour, std::uint64_t actor, const std::string& detail,
                             double now) {
            MarkScreened(m.id, verdict, rumour, actor, m.events, detail, now, m.day);
            for (const auto& [id, day] : m.stretchIds) MarkScreened(id, verdict, rumour, actor, {}, detail, now, day);
        }

        /** A failed screening or seeding: try again next sweep, or give up after a few. */
        bool Failed(std::int64_t memory, std::uint64_t actor, const std::string& why, double now) {
            bool giveUp;
            {
                std::lock_guard lk(g_lock);
                giveUp = ++g_failures[memory] >= kMaxAttempts;
                if (!giveUp) g_screened.erase(memory);
            }
            if (giveUp) MarkScreened(memory, "failed", 0, actor, {}, why, now);
            return giveUp;
        }

        // ---- Answers ----

        std::map<std::string, Verdict> ParseDecision(const json& j, std::size_t count) {
            std::map<std::string, Verdict> out;
            const auto                     answers = j.value("answers", json::object());
            for (std::size_t i = 0; i < count; ++i) {
                const auto key = Key('m', i);
                Verdict    v;
                if (auto a = answers.find("spread_" + key); a != answers.end() && a->is_object()) {
                    if (a->contains("noul") && (*a)["noul"].is_number()) v.spread = (*a)["noul"].get<double>();
                    else if (a->contains("choice") && (*a)["choice"].is_string()) v.spread = (*a)["choice"] == "true" ? 1.0 : 0.0;
                }
                if (auto a = answers.find("interest_" + key); a != answers.end() && a->is_object()) {
                    // A score is the expected level counted from 0 (probabilities over "0".."4"), so the
                    // template's "1".."5" lines come back one lower. Kept unrounded: "mostly a 2, some
                    // 3s" (2.75) should fall short of a bar of 3, not round up to it.
                    if (a->contains("score") && (*a)["score"].is_number()) v.interest = (*a)["score"].get<double>() + 1.0;
                    else if (a->contains("choice") && (*a)["choice"].is_string()) {
                        try {
                            v.interest = std::stod((*a)["choice"].get<std::string>());
                        } catch (...) {
                        }
                    }
                }
                if (auto a = answers.find("same_" + key); a != answers.end() && a->is_object() && a->contains("choice") &&
                                                          (*a)["choice"].is_string()) {
                    v.same = (*a)["choice"].get<std::string>();
                }
                // Unanswered, the discreet reading: the gist.
                if (auto a = answers.find("tell_" + key); a != answers.end() && a->is_object() && a->contains("choice") &&
                                                          (*a)["choice"].is_string()) {
                    v.everything = (*a)["choice"] == "everything";
                }
                v.interest = std::clamp(v.interest, 0.0, 5.0);
                out[key] = v;
            }
            return out;
        }

        /** The chat fallback's answer: one line per memory, "m1: spread yes; tell gist; interest 4; same new". */
        std::map<std::string, Verdict> ParseScreenChat(std::string text) {
            if (auto t = text.rfind("</think>"); t != std::string::npos) text = text.substr(t + 8);
            static const std::regex line(R"(^\W*m\s*(\d+)\b(.*)$)", std::regex::icase);
            static const std::regex spread(R"(spread\W+(yes|no))", std::regex::icase);
            static const std::regex tell(R"(tell\W+(everything|gist))", std::regex::icase);
            static const std::regex interest(R"(interest\W+([1-5]))", std::regex::icase);
            static const std::regex same(R"(same\W+(new|[rm]\d+))", std::regex::icase);
            std::map<std::string, Verdict> out;
            std::istringstream             in(text);
            std::string                    l;
            std::smatch                    m, x;
            while (std::getline(in, l)) {
                if (!std::regex_match(l, m, line)) continue;
                Verdict    v;
                const auto rest = m[2].str();
                if (std::regex_search(rest, x, spread)) v.spread = (x[1].str()[0] == 'y' || x[1].str()[0] == 'Y') ? 1.0 : 0.0;
                if (std::regex_search(rest, x, tell)) v.everything = x[1].str()[0] == 'e' || x[1].str()[0] == 'E';
                if (std::regex_search(rest, x, interest)) v.interest = std::stoi(x[1].str());
                if (std::regex_search(rest, x, same)) {
                    v.same = x[1].str();
                    for (auto& c : v.same) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
                }
                out["m" + m[1].str()] = v;
            }
            return out;
        }

        struct Seed {
            bool                     skip = false;
            std::string              telling;
            std::vector<std::size_t> about;  // indexes into that memory's people
            std::vector<std::string> topics;
            std::vector<std::string> absent;  // names the writer says weren't there, lower case
            std::string              part;    // how the teller knows of it, as the writer sees it: "was there", "told by Ysolda"
            std::string              plan;    // for news of a plan, when it's to happen: "today", "tomorrow", "3 days", "someday"
        };

        /** The seed writer's answer: a block per memory, "m1" then telling / about / topics lines, or skip. */
        std::map<std::size_t, Seed> ParseSeeds(std::string text) {
            if (auto t = text.rfind("</think>"); t != std::string::npos) text = text.substr(t + 8);
            static const std::regex head(R"(^\W*m\s*(\d+)\b\W*(.*)$)", std::regex::icase);
            static const std::regex field(R"(^\W*(part|telling|about|absent|plan|topics)\W*:\s*(.*)$)", std::regex::icase);
            static const std::regex skipWord(R"(^\W*skip\b)", std::regex::icase);
            static const std::regex sKey(R"(\bs\s*(\d+)\b)", std::regex::icase);
            static const std::regex fieldLine(R"(^\W*(part|telling|about|absent|plan|topics)\b.*)", std::regex::icase);
            std::map<std::size_t, Seed> out;
            std::optional<std::size_t>  cur;
            std::string                 last;
            std::istringstream          in(text);
            std::string                 l;
            std::smatch                 m;
            auto                        apply = [&](const std::string& name, const std::string& value) {
                auto& s = out[*cur];
                if (name == "telling") {
                    s.telling = Trim(value);
                } else if (name == "about") {
                    for (std::sregex_iterator it(value.begin(), value.end(), sKey), end; it != end; ++it) {
                        const auto n = std::stoul((*it)[1].str());
                        if (n > 0) s.about.push_back(n - 1);
                    }
                } else if (name == "absent") {
                    std::istringstream parts(value);
                    std::string        n;
                    while (std::getline(parts, n, ',')) {
                        n = Lower(Trim(n));
                        if (!n.empty() && n != "none" && n != "nobody") s.absent.push_back(n);
                    }
                } else if (name == "part") {
                    s.part = Trim(value);
                } else if (name == "plan") {
                    s.plan = Lower(Trim(value));
                } else if (name == "topics") {
                    std::istringstream parts(value);
                    std::string        t;
                    while (std::getline(parts, t, ',')) {
                        t = Trim(t);
                        for (auto& c : t) c = static_cast<char>(c == ' ' ? '_' : std::tolower(static_cast<unsigned char>(c)));
                        if (!t.empty() && t.size() < 24) s.topics.push_back(t);
                    }
                }
                last = name;
            };
            while (std::getline(in, l)) {
                if (Trim(l).empty()) continue;
                if (!std::regex_match(l, fieldLine) && std::regex_match(l, m, head)) {
                    cur = std::stoul(m[1].str());
                    last.clear();
                    out[*cur];
                    const auto rest = m[2].str();
                    std::smatch f;
                    if (std::regex_search(rest, skipWord)) out[*cur].skip = true;
                    else if (std::regex_match(rest, f, field)) apply(Lower(f[1].str()), f[2].str());
                    continue;
                }
                if (!cur) continue;
                if (std::regex_match(l, m, field)) {
                    apply(Lower(m[1].str()), m[2].str());
                } else if (std::regex_search(l, skipWord) && out[*cur].telling.empty()) {
                    out[*cur].skip = true;
                } else if (last == "telling") {
                    out[*cur].telling += " " + Trim(l);  // a telling that ran onto another line
                }
            }
            for (auto& [k, s] : out) {
                auto& t = s.telling;
                while (!t.empty() && (t.front() == '"' || t.front() == '\'' || t.front() == '*')) t.erase(t.begin());
                while (!t.empty() && (t.back() == '"' || t.back() == '\'' || t.back() == '*')) t.pop_back();
                t = Trim(t);
            }
            return out;
        }

        /** The game day news of a plan stops being news, from the writer's answer (no, today, tomorrow,
         *  "3 days", someday) and the day of the memory: midday of the day it's to happen, or the end of the
         *  memory's own day. Nullopt if it isn't a plan, or has no day: models call too much that has happened
         *  a plan for "someday", and that would cut it short. */
        std::optional<double> DueDay(const std::string& answer, double memoryDay, double now) {
            auto has = [&](std::string_view w) { return answer.find(w) != std::string::npos; };
            if (answer.empty() || answer.starts_with("no") || has("already")) return std::nullopt;
            const double day = std::floor(memoryDay >= 0.0 ? memoryDay : now);
            if (has("tomorrow")) return day + 1.5;
            if (has("today") || has("tonight") || has("hour")) return day + 1.0;
            if (const auto digit = answer.find_first_of("0123456789"); digit != std::string::npos) {
                const double n = std::min(1000.0, std::strtod(answer.c_str() + digit, nullptr)) * (has("week") ? 7.0 : 1.0);
                return n < 1.0 ? day + 1.0 : day + std::floor(n) + 0.5;
            }
            return std::nullopt;
        }

        // ---- Screening ----

        json ScreenContext(const Person& p) {
            json mems = json::array();
            for (std::size_t i = 0; i < p.memories.size(); ++i) {
                json earlier = json::array();
                for (std::size_t k = 0; k < i; ++k) {
                    earlier.push_back({ { "key", Key('m', k) }, { "content", OneLine(p.memories[k].text).substr(0, 160) } });
                }
                mems.push_back({ { "key", Key('m', i) }, { "content", OneLine(p.memories[i].text) }, { "earlier", earlier } });
            }
            json rumours = json::array();
            for (std::size_t i = 0; i < p.known.size(); ++i) {
                rumours.push_back({ { "key", Key('r', i) }, { "content", OneLine(p.known[i].second) } });
            }
            return json{ { "screen_npc", p.uuid },
                         { "screen_name", p.name },
                         { "screen_gossip", GossipWords(p.gossip) },
                         { "screen_group", Retell::LineOf(p.mills.front()) },
                         { "screen_memories", mems },
                         { "screen_rumours", rumours },
                         { "screen_back", p.back },
                         { "screen_note_groups", Never::WantsGroups() },
                         { "screen_count", p.memories.size() } };
        }

        void Post(ScreenResult r) {
            std::lock_guard lk(g_lock);
            g_screenResults.push_back(std::move(r));
        }

        void ScreenByChat(unsigned gen, const Person& p) {
            {
                std::lock_guard lk(g_lock);
                ++g_screening;
            }
            const bool queued = SkyrimNet::SendCustomPrompt(kScreenPrompt, kScreenPrompt, Text::Dump(ScreenContext(p)),
                                                            [gen, p](std::string text, bool ok) {
                                                                ScreenResult r{ gen, p };
                                                                if (ok) r.verdicts = ParseScreenChat(text);
                                                                else r.error = text.substr(0, 200);
                                                                Post(std::move(r));
                                                            });
            if (!queued) Post(ScreenResult{ gen, p, std::nullopt, "SkyrimNet couldn't queue the chat screening" });
        }

        void Screen(unsigned gen, const Person& p) {
            bool chat;
            {
                std::lock_guard lk(g_lock);
                chat = g_noRoute;
            }
            if (chat) {
                ScreenByChat(gen, p);
                return;
            }
            {
                std::lock_guard lk(g_lock);
                ++g_screening;
            }
            const bool queued = SkyrimNet::SendCustomDecision(kScreenTemplate, Text::Dump(ScreenContext(p)),
                                                              [gen, p](std::string, std::string text, bool ok) {
                                                                  ScreenResult r{ gen, p };
                                                                  const auto   j = json::parse(text, nullptr, false);
                                                                  if (ok && j.is_object()) {
                                                                      r.verdicts = ParseDecision(j, p.memories.size());
                                                                      bool first;
                                                                      {
                                                                          std::lock_guard lk(g_lock);
                                                                          first = !std::exchange(g_decisionLogged, true);
                                                                      }
                                                                      if (first) logger::info("Harvest: first screening answer, as given: {}", text.substr(0, 2000));
                                                                  } else {
                                                                      r.error = j.is_object() ? j.value("error", "") + ": " + j.value("message", "") : text.substr(0, 200);
                                                                      r.noRoute = j.is_object() && j.value("error", "") == "no_decisions_route";
                                                                  }
                                                                  Post(std::move(r));
                                                              });
            if (!queued) Post(ScreenResult{ gen, p, std::nullopt, "SkyrimNet couldn't queue the decision (needs API v12)" });
        }

        /** Act on one person's answers: reinforce, reject, or accept for seeding. */
        void Judge(const Person& p, const std::map<std::string, Verdict>& verdicts, double now) {
            // The screening prompt handed over their NPC groups, which may be the first we've heard of them.
            if (Never::For(p.form, 0) & Never::kStart) {
                logger::info("Harvest: {} never starts talk (gossips.ini), so {} screened memories are left at that", p.name, p.memories.size());
                for (const auto& m : p.memories) MarkWithStretch(m, "rejected", 0, p.uuid, "never starts talk (gossips.ini)", now);
                return;
            }
            const double threshold = std::max(0.05, Settings::ScreenThreshold() - Settings::GossipThresholdBonus() * p.gossip);
            const int    minInterest = Settings::MinInterest();
            std::map<std::string, std::size_t> acceptedAt;  // memory key -> index in g_accepted

            for (std::size_t i = 0; i < p.memories.size(); ++i) {
                const auto& m = p.memories[i];
                const auto  key = Key('m', i);
                auto        it = verdicts.find(key);
                if (it == verdicts.end() || it->second.spread < 0.0) {
                    Failed(m.id, p.uuid, "no answer for " + key, now);
                    continue;
                }
                const auto&       v = it->second;
                const std::string detail = fmt::format("spread {:.2f} (needs {:.2f}), tell {}, interest {:.2f} (needs {}), same {}", v.spread,
                                                       threshold, v.everything ? "everything" : "gist", v.interest, minInterest, v.same);
                const std::string head = fmt::format("Harvest: {} {} (memory {}, importance {:.2f})", p.name, key, m.id, m.importance);

                // Talk already going round: this is it reaching them, or reaching them again.
                if (auto r = IndexOf(v.same, 'r'); r && *r < p.known.size() && Rumours::IsLive(p.known[*r].first)) {
                    const auto rid = p.known[*r].first;
                    logger::info("{}: the same as rumour #{}; {}", head, rid, detail);
                    Rumours::Reinforce(rid, p.mills, p.form, now);
                    MarkWithStretch(m, "same", rid, p.uuid, detail, now);
                    continue;
                }
                if (v.spread < threshold || v.interest < minInterest) {
                    logger::info("{}: kept to themselves; {}: {}", head, detail, OneLine(m.text));
                    MarkWithStretch(m, "rejected", 0, p.uuid, detail, now);
                    continue;
                }
                // Another of their memories of the same happening, accepted just now.
                if (auto j = IndexOf(v.same, 'm'); j && *j < i) {
                    std::lock_guard lk(g_lock);
                    if (auto at = acceptedAt.find(Key('m', *j)); at != acceptedAt.end()) {
                        auto& a = g_accepted[at->second];
                        a.ownIds.push_back({ m.id, m.day });
                        a.ownIds.insert(a.ownIds.end(), m.stretchIds.begin(), m.stretchIds.end());
                        a.alsoTexts.push_back(m.text);
                        a.alsoTexts.insert(a.alsoTexts.end(), m.stretchTexts.begin(), m.stretchTexts.end());
                        a.m.events.insert(a.m.events.end(), m.events.begin(), m.events.end());
                        a.interest = std::max(a.interest, v.interest);
                        logger::info("{}: the same happening as their {}; {}", head, v.same, detail);
                        continue;
                    }
                }
                logger::info("{}: accepted; {}: {}", head, detail, OneLine(m.text));
                Accepted a;
                a.who = p;
                a.who.memories.clear();
                a.who.known.clear();
                a.m = m;
                a.ownIds = m.stretchIds;
                a.alsoTexts = m.stretchTexts;
                a.interest = v.interest;
                a.spread = v.spread;
                a.everything = v.everything;
                std::lock_guard lk(g_lock);
                acceptedAt[key] = g_accepted.size();
                g_accepted.push_back(std::move(a));
            }
        }

        void HandleScreenResults(double now) {
            std::vector<ScreenResult> results;
            {
                std::lock_guard lk(g_lock);
                results.swap(g_screenResults);
                g_screening -= static_cast<int>(results.size());
                if (g_screening < 0) g_screening = 0;
            }
            for (auto& r : results) {
                if (r.gen != g_generation) continue;
                if (!r.verdicts && r.noRoute) {
                    bool first;
                    {
                        std::lock_guard lk(g_lock);
                        first = !std::exchange(g_noRoute, true);
                    }
                    if (first) logger::info("Harvest: SkyrimNet has no decision provider, so screening asks the rumour_screen chat prompt instead");
                    ScreenByChat(r.gen, r.who);
                    continue;
                }
                if (!r.verdicts) {
                    logger::warn("Harvest: screening {}'s memories failed ({}); trying again next harvest", r.who.name, r.error);
                    for (const auto& m : r.who.memories) Failed(m.id, r.who.uuid, r.error, now);
                    continue;
                }
                Judge(r.who, *r.verdicts, now);
            }
        }

        // ---- Seeding ----

        bool ShareEvents(const std::vector<std::int64_t>& a, const std::vector<std::int64_t>& b) {
            for (auto x : a) {
                if (std::find(b.begin(), b.end(), x) != b.end()) return true;
            }
            return false;
        }

        // Words of a name that say what someone is, not who: never matched alone.
        const std::set<std::string_view> kTitles = { "Jarl", "Thane", "Lord", "Lady", "Captain", "General", "Legate",
                                                     "Brother", "Sister", "High", "Elder", "Master", "Greater", "Lesser",
                                                     "Young", "Old", "Maiden", "Huntress", "Unbreakable" };

        /** Whether the text has this word or name as a whole word. With `people`, not where it's a
         *  possessive before another capitalised word, as in a shop's name ("Arcadia's Cauldron"),
         *  nor a one-word name followed by another capitalised word, which is someone else's name
         *  (Balgruuf's son Nelkir isn't the Silver Hand's Nelkir Ollrodsen). "I" after it is fine. */
        bool HasWord(std::string_view text, std::string_view w, bool people = false) {
            auto upperAt = [&](std::size_t i) { return i < text.size() && std::isupper(static_cast<unsigned char>(text[i])); };
            for (auto at = text.find(w); at != std::string_view::npos; at = text.find(w, at + 1)) {
                const auto end = at + w.size();
                const bool before = at == 0 || !std::isalnum(static_cast<unsigned char>(text[at - 1]));
                const bool after = end >= text.size() || !std::isalnum(static_cast<unsigned char>(text[end]));
                if (!before || !after) continue;
                if (people) {
                    if (text.substr(end).starts_with("'s ") && upperAt(end + 3)) continue;
                    const bool pronounI = end + 1 < text.size() && text[end + 1] == 'I' &&
                                          (end + 2 >= text.size() || !std::isalnum(static_cast<unsigned char>(text[end + 2])));
                    if (w.find(' ') == std::string_view::npos && text.substr(end).starts_with(" ") && upperAt(end + 1) && !pronounI) continue;
                }
                return true;
            }
            return false;
        }

        /** Whether a memory names someone: their full name, or one of its words that isn't a title, as a
         *  whole word ("Camilla" for Camilla Valerius, "Balgruuf" for Jarl Balgruuf the Greater). */
        bool Names(const std::string& text, const std::string& name) {
            if (name.empty()) return false;
            if (HasWord(text, name)) return true;
            std::string_view rest = name;
            while (!rest.empty()) {
                const auto       sp = rest.find(' ');
                std::string_view w = rest.substr(0, sp);
                rest = sp == std::string_view::npos ? std::string_view{} : rest.substr(sp + 1);
                if (w.size() >= 4 && std::isupper(static_cast<unsigned char>(w[0])) && !kTitles.contains(w) && HasWord(text, w)) return true;
            }
            return false;
        }

        std::string_view FirstWord(std::string_view name) { return name.substr(0, name.find(' ')); }

        /** People a telling names who weren't there: named people the mills know, by full name or a first
         *  name nobody else they know has, other than those SkyrimNet had nearby when the memory formed
         *  (the People line: the owner, the player, related_actors) and the witnesses folded in. As
         *  their names, for AddRumour's `absent`. */
        std::vector<std::string> NamedButAbsent(const std::string& telling, const std::vector<RE::FormID>& present) {
            constexpr std::size_t    kMaxAbsent = 4;
            std::vector<std::string> out;
            auto                     set = Mills::Current();
            if (!set || telling.empty()) return out;
            std::set<RE::FormID> there;  // base forms
            for (auto f : present) {
                there.insert(f);
                if (auto it = set->baseOfRef.find(f); it != set->baseOfRef.end()) there.insert(it->second);
                if (auto* a = RE::TESForm::LookupByID<RE::Actor>(f); a && a->GetActorBase()) there.insert(a->GetActorBase()->GetFormID());
            }
            std::map<std::string_view, int> firsts;
            for (const auto& [k, p] : set->persons) {
                if (p.unique && !p.name.empty()) ++firsts[FirstWord(p.name)];
            }
            for (const auto& [k, p] : set->persons) {
                if (!p.unique || p.name.empty() || there.contains(p.npc) || there.contains(p.key)) continue;
                const auto first = FirstWord(p.name);
                const bool byFirst = first.size() >= 4 && first != std::string_view(p.name) && !kTitles.contains(first) && firsts[first] == 1;
                if (!HasWord(telling, p.name, true) && !(byFirst && HasWord(telling, first, true))) continue;
                if (std::find(out.begin(), out.end(), p.name) == out.end()) out.push_back(p.name);
                if (out.size() >= kMaxAbsent) break;
            }
            return out;
        }

        /** Two people's memories of one happening that SkyrimNet gave no event in common: formed within
         *  harvest.same_happening_hours of each other, by people with a group in common, who were together
         *  there (either memory names the other person, or both name someone besides the player). */
        bool SameHappening(const Accepted& a, const Accepted& b, std::uint64_t playerUuid) {
            const double close = Settings::SameHappeningHours() / 24.0;
            if (close <= 0.0 || a.who.form == b.who.form || a.m.day < 0.0 || b.m.day < 0.0 || std::abs(a.m.day - b.m.day) > close) return false;
            const bool shareGroup = std::any_of(a.who.mills.begin(), a.who.mills.end(), [&](const std::string& m) {
                return std::find(b.who.mills.begin(), b.who.mills.end(), m) != b.who.mills.end();
            });
            if (!shareGroup) return false;
            auto has = [](const std::vector<std::uint64_t>& v, std::uint64_t x) { return x && std::find(v.begin(), v.end(), x) != v.end(); };
            if (has(a.m.related, b.who.uuid) || has(b.m.related, a.who.uuid)) return true;
            if (Names(a.m.text, b.who.name) || Names(b.m.text, a.who.name)) return true;
            return std::any_of(a.m.related.begin(), a.m.related.end(), [&](std::uint64_t x) { return x != playerUuid && has(b.m.related, x); });
        }

        void StartSeeding(unsigned gen) {
            std::vector<Accepted> batch;
            const auto            playerUuid = SkyrimNet::UUIDOf(kPlayer);
            {
                std::lock_guard lk(g_lock);
                if (g_screening > 0 || g_seeding || g_accepted.empty() || Clock::now() < g_seedRetryAt) return;
                // One person's memories close together in time are one happening. The most important is
                // written, with the others beside it for the writer.
                {
                    std::vector<std::size_t> order;
                    for (std::size_t i = 0; i < g_accepted.size(); ++i) order.push_back(i);
                    std::stable_sort(order.begin(), order.end(), [](std::size_t x, std::size_t y) {
                        const auto &a = g_accepted[x], &b = g_accepted[y];
                        return a.who.uuid != b.who.uuid ? a.who.uuid < b.who.uuid : a.m.day < b.m.day;
                    });
                    std::vector<bool> folded(g_accepted.size(), false);
                    for (std::size_t s = 0; s < order.size();) {
                        const auto& first = g_accepted[order[s]];
                        std::size_t e = s + 1;
                        while (e < order.size() && first.who.uuid && first.m.day >= 0.0) {
                            const auto &prev = g_accepted[order[e - 1]], &next = g_accepted[order[e]];
                            if (next.who.uuid != first.who.uuid || next.m.day - prev.m.day > kSameStretchDays) break;
                            ++e;
                        }
                        if (e - s > 1) {
                            std::size_t top = order[s];
                            for (std::size_t k = s; k < e; ++k) {
                                const auto& c = g_accepted[order[k]];
                                if (c.m.importance > g_accepted[top].m.importance) top = order[k];
                            }
                            auto&       main = g_accepted[top];
                            std::string ids;
                            for (std::size_t k = s; k < e; ++k) {
                                if (order[k] == top) continue;
                                auto& o = g_accepted[order[k]];
                                ids += fmt::format("{}{}", ids.empty() ? "" : ", ", o.m.id);
                                main.ownIds.push_back({ o.m.id, o.m.day });
                                main.ownIds.insert(main.ownIds.end(), o.ownIds.begin(), o.ownIds.end());
                                main.alsoTexts.push_back(o.m.text);
                                main.alsoTexts.insert(main.alsoTexts.end(), o.alsoTexts.begin(), o.alsoTexts.end());
                                main.alsoIds.insert(main.alsoIds.end(), o.alsoIds.begin(), o.alsoIds.end());
                                main.m.events.insert(main.m.events.end(), o.m.events.begin(), o.m.events.end());
                                main.witnesses.insert(main.witnesses.end(), o.witnesses.begin(), o.witnesses.end());
                                main.interest = std::max(main.interest, o.interest);
                                folded[order[k]] = true;
                            }
                            logger::info("Harvest: {}'s memories {} and {} are one stretch of time; writing {}", main.who.name, ids,
                                         main.m.id, main.m.id);
                        }
                        s = e;
                    }
                    std::vector<Accepted> kept;
                    for (std::size_t i = 0; i < g_accepted.size(); ++i) {
                        if (!folded[i]) kept.push_back(std::move(g_accepted[i]));
                    }
                    g_accepted = std::move(kept);
                }
                // The likeliest talk first; then several witnesses' memories of one happening become one rumour.
                std::stable_sort(g_accepted.begin(), g_accepted.end(), [](const Accepted& a, const Accepted& b) {
                    if (a.interest != b.interest) return a.interest > b.interest;
                    return a.m.importance > b.m.importance;
                });
                std::vector<Accepted> rest;
                const auto            max = static_cast<std::size_t>(Settings::MaxSeedsPerSweep());
                for (auto& a : g_accepted) {
                    auto same = std::find_if(batch.begin(), batch.end(), [&](const Accepted& b) {
                        return !a.m.events.empty() && ShareEvents(a.m.events, b.m.events);
                    });
                    // Witnesses SkyrimNet didn't link: close in time, in a group they share, and together.
                    if (same == batch.end()) {
                        same = std::find_if(batch.begin(), batch.end(), [&](const Accepted& b) { return SameHappening(a, b, playerUuid); });
                        if (same != batch.end()) {
                            logger::info("Harvest: {}'s memory {} and {}'s memory {} are one happening (formed {:.0f} min apart, in a group "
                                         "they share, together); writing {}",
                                         same->who.name, same->m.id, a.who.name, a.m.id, std::abs(a.m.day - same->m.day) * 1440.0, same->m.id);
                        }
                    }
                    if (same != batch.end()) {
                        if (same->who.form != a.who.form) same->witnesses.emplace_back(a.who.form, a.who.mills);
                        if (same->who.form == a.who.form) {
                            same->ownIds.push_back({ a.m.id, a.m.day });
                            same->ownIds.insert(same->ownIds.end(), a.ownIds.begin(), a.ownIds.end());
                            same->alsoTexts.push_back(a.m.text);
                            // Another witness's aren't added: it isn't written from theirs (g_eventRumour).
                            same->m.events.insert(same->m.events.end(), a.m.events.begin(), a.m.events.end());
                        } else {
                            same->alsoIds.push_back(a.m.id);
                            for (const auto& [id, day] : a.ownIds) same->alsoIds.push_back(id);
                        }
                        same->alsoIds.insert(same->alsoIds.end(), a.alsoIds.begin(), a.alsoIds.end());
                        continue;
                    }
                    if (batch.size() < max) batch.push_back(std::move(a));
                    else rest.push_back(std::move(a));
                }
                g_accepted = std::move(rest);
                g_seeding = true;
            }

            // Who each memory may be about: its owner, the player, and the others SkyrimNet linked to it.
            std::vector<Whom> named{ { kPlayer } };
            for (const auto& a : batch) {
                for (auto u : a.m.related) {
                    if (const auto f = SkyrimNet::FormOf(u)) named.push_back({ f });
                }
            }
            const auto live = Look(gen, named);
            if (!live) return;  // the save closed, and what it was writing went with it
            std::unordered_map<RE::FormID, std::string> nameOf;
            for (std::size_t i = 0; i < named.size(); ++i) nameOf[named[i].form] = (*live)[i].name;
            std::vector<std::vector<RE::FormID>> subjects;
            std::string                          block;
            for (std::size_t i = 0; i < batch.size(); ++i) {
                const auto&              a = batch[i];
                std::vector<RE::FormID>  forms{ a.who.form };
                std::vector<std::string> names{ a.who.name + " (who remembers it)" };
                auto add = [&](RE::FormID f, const std::string& note) {
                    if (!f || forms.size() >= kMaxSubjects) return;
                    for (auto g : forms) {
                        if (g == f) return;
                    }
                    const auto n = nameOf.find(f);
                    if (n == nameOf.end() || n->second.empty()) return;
                    forms.push_back(f);
                    names.push_back(n->second + note);
                };
                std::string otherNames;
                const auto  others = Settings::PlayerNames();
                for (const auto& n : *others) otherNames += (otherNames.empty() ? ", also called " : " or ") + n;
                add(kPlayer, " (the player" + otherNames + ")");
                for (auto u : a.m.related) {
                    if (u == playerUuid || u == a.who.uuid) continue;
                    add(SkyrimNet::FormOf(u), "");
                }
                std::string people;
                for (std::size_t k = 0; k < names.size(); ++k) people += fmt::format("{}s{} = {}", k ? "; " : "", k + 1, names[k]);
                std::string also;
                for (const auto& t : a.alsoTexts) also += fmt::format("\nTheir other memory of it: {}", OneLine(t).substr(0, 240));
                block += fmt::format("{}\nWho remembers it: {}, one of {}\nTheir memory: {}{}\nHow much they'd tell: {}\nPeople: {}\n\n",
                                     Key('m', i), a.who.name, Retell::LineOf(a.who.mills.front()), OneLine(a.m.text), also,
                                     Wording::Say(a.everything ? "memories.tell_everything" : "memories.tell_gist"),
                                     people);
                subjects.push_back(std::move(forms));
            }
            const json ctx = { { "seedMemories", Trim(block) }, { "seedCount", batch.size() } };
            logger::info("Harvest: writing {} rumour(s) from memories", batch.size());

            SeedResult pending{ gen, batch, subjects };
            const bool queued = SkyrimNet::SendCustomPrompt(kSeedPrompt, kSeedPrompt, Text::Dump(ctx), [pending](std::string text, bool ok) mutable {
                if (ok) pending.text = std::move(text);
                else pending.error = text.substr(0, 200);
                std::lock_guard lk(g_lock);
                g_seedResults.push_back(std::move(pending));
            });
            if (!queued) {
                std::lock_guard lk(g_lock);
                g_seedResults.push_back(SeedResult{ gen, std::move(batch), {}, std::nullopt, "SkyrimNet couldn't queue the call (needs API v8+)" });
            }
        }

        // ---- Remembering the telling ----

        /** SkyrimNet gives tags as a JSON array, or as the array's text. */
        bool HasTag(const json& row, std::string_view tag) {
            auto t = row.contains("tags") ? row["tags"] : json();
            if (t.is_string()) t = json::parse(t.get<std::string>(), nullptr, false);
            if (!t.is_array()) return false;
            for (const auto& x : t) {
                if (x.is_string() && x.get<std::string>() == tag) return true;
            }
            return false;
        }

        /** The one a rumour starts with remembers starting it, so they know it was them when asked
         *  who's been talking. Only they do: those it hops to later hear it offstage, and a telling
         *  on screen is SkyrimNet's to remember. */
        void RememberTelling(const Accepted& a, std::int32_t rid, const std::string& telling, double now) {
            std::string group = a.who.mills.empty() ? std::string("people") : Retell::LineOf(a.who.mills.front());
            if (const auto cut = group.find_first_of(":."); cut != std::string::npos) group.resize(cut);
            group = Trim(group);
            std::string place;
            if (auto set = Mills::Current(); set && !a.who.mills.empty()) {
                if (const auto* m = set->Find(a.who.mills.front())) place = m->placeName;
            }
            const auto text = Wording::Say("memories.spread_it", { { "group", group }, { "story", Trim(telling) } });
            const auto id = SkyrimNet::AddMemory(a.who.form, text, kToldImportance, "EXPERIENCE", place,
                                                 json::array({ kOwnTag, "gossip", "rumor" }).dump());
            if (!id) {
                logger::warn("Harvest: couldn't store {}'s memory of telling rumour #{}", a.who.name, rid);
                return;
            }
            MarkScreened(id, "own", rid, a.who.uuid, {}, "", now);
            logger::info("Harvest: {} remembers telling rumour #{} (memory {})", a.who.name, rid, id);
        }

        void SeedFailed(Accepted a, const std::string& why, double now) {
            if (++a.attempts < kMaxAttempts) {
                std::lock_guard lk(g_lock);
                g_accepted.push_back(std::move(a));
                return;
            }
            logger::warn("Harvest: gave up writing a rumour from {}'s memory {} ({})", a.who.name, a.m.id, why);
            MarkScreened(a.m.id, "seed_failed", 0, a.who.uuid, a.m.events, why, now);
            MarkFolded(a, "seed_failed", 0, why, now);
        }

        void HandleSeedResults(double now) {
            std::vector<SeedResult> results;
            {
                std::lock_guard lk(g_lock);
                results.swap(g_seedResults);
                if (!results.empty()) g_seeding = false;
            }
            for (auto& r : results) {
                if (r.gen != g_generation) continue;
                if (!r.text) {
                    logger::warn("Harvest: the rumour_seed call failed ({}); trying again in a minute", r.error);
                    {
                        std::lock_guard lk(g_lock);
                        g_seedRetryAt = Clock::now() + std::chrono::seconds(60);
                    }
                    for (auto& a : r.batch) SeedFailed(std::move(a), r.error, now);
                    continue;
                }
                const auto seeds = ParseSeeds(*r.text);
                for (std::size_t i = 0; i < r.batch.size(); ++i) {
                    auto& a = r.batch[i];
                    auto  s = seeds.find(i + 1);
                    if (s == seeds.end() || (!s->second.skip && s->second.telling.empty())) {
                        SeedFailed(std::move(a), "no telling for " + Key('m', i) + " in: " + OneLine(*r.text).substr(0, 300), now);
                        continue;
                    }
                    if (s->second.skip) {
                        logger::info("Harvest: the writer found nothing to tell in {}'s memory {}", a.who.name, a.m.id);
                        MarkScreened(a.m.id, "skipped", 0, a.who.uuid, a.m.events, "", now);
                        MarkFolded(a, "skipped", 0, "", now);
                        continue;
                    }
                    // A plan is news until its day comes. One that came and went before it was harvested isn't.
                    const auto due = DueDay(s->second.plan, a.m.day, now);
                    if (due && *due <= now) {
                        logger::info("Harvest: {}'s memory {} is of a plan ({}), and its day has passed; not telling it", a.who.name,
                                     a.m.id, s->second.plan);
                        MarkScreened(a.m.id, "skipped", 0, a.who.uuid, a.m.events, "its day had passed", now);
                        MarkFolded(a, "skipped", 0, "", now);
                        continue;
                    }
                    json about = json::array();
                    for (auto k : s->second.about) {
                        if (k < r.subjects[i].size()) about.push_back(r.subjects[i][k]);
                    }
                    // Named by a name the game doesn't know them by, the player is still in it. Not checked for
                    // the name it does know: that one may be a plain word, such as "Adventurer".
                    if (Rumours::NamesPlayerOtherwise(s->second.telling) && std::find(about.begin(), about.end(), json(kPlayer)) == about.end()) {
                        about.push_back(kPlayer);
                    }
                    // The one whose memory it is, and the witnesses whose memories were folded in, were
                    // there: they go by their own memories of it, so the talk stays out of their bios
                    // and their gossip, and nobody tells their own story back as hearsay.
                    json wereThere = json::array({ a.who.form });
                    for (const auto& [f, mills] : a.witnesses) wereThere.push_back(f);
                    // Anyone else the telling names wasn't there (SkyrimNet had them nowhere near): the
                    // talk is about them, and they're the last to hear it.
                    auto present = r.subjects[i];
                    for (const auto& [f, mills] : a.witnesses) present.push_back(f);
                    // Only those the writer, who read the whole memory, says weren't there: SkyrimNet's
                    // list of who was misses people in a follower's trip summary.
                    std::vector<std::string> absent, wasThere;
                    for (auto& n : NamedButAbsent(s->second.telling, present)) {
                        const auto low = Lower(n);
                        const auto first = Lower(std::string(FirstWord(n)));
                        const bool agreed = std::any_of(s->second.absent.begin(), s->second.absent.end(), [&](const std::string& w) {
                            return w == low || w == first || HasWord(low, w) || HasWord(w, low);
                        });
                        (agreed ? absent : wasThere).push_back(std::move(n));
                    }
                    // The telling is theirs, in the first person: they tell it themselves, and their own
                    // mills, like every other, have it retold as talk about what they told.
                    json request = { { "source", "RumourEngine" },
                                           { "key", fmt::format("mem:{}", a.m.id) },
                                           { "text", s->second.telling },
                                           { "origin", { { "mills", a.who.mills }, { "teller", a.who.form } } },
                                           { "notability", NotabilityOf(a.interest) },
                                           { "subjects", about },
                                           { "topics", s->second.topics },
                                           { "known_better_by", wereThere },
                                           { "absent", absent },
                                           // Time for them to tell it around before their people are talking
                                           // about it; they can tell it themselves at once.
                                           { "delay_hours", Settings::HarvestDelayHours() } };
                    if (due) request["due"] = *due;
                    std::string error;
                    const auto  rid = Rumours::Add(Text::Dump(request), error);
                    if (!rid) {
                        SeedFailed(std::move(a), "AddRumour: " + error, now);
                        continue;
                    }
                    // Who else was around, named in it or not: what this one tells of it is no news to them.
                    // SkyrimNet lists nobody for a follower's memories of the road, but the player was on it.
                    std::vector<RE::FormID> around;
                    if (a.who.back) around.push_back(kPlayer);
                    for (auto u : a.m.related) {
                        if (const auto f = SkyrimNet::FormOf(u); f && f != a.who.form) around.push_back(f);
                    }
                    const bool withPlayer = std::find(around.begin(), around.end(), kPlayer) != around.end();
                    Rumours::SetPresent(rid, around);
                    std::string absentList, thereList;
                    for (const auto& n : absent) absentList += (absentList.empty() ? "" : ", ") + n;
                    for (const auto& n : wasThere) thereList += (thereList.empty() ? "" : ", ") + n;
                    logger::info("Harvest: rumour #{} from {}'s memory {} (interest {:.2f}, {} other witness(es), the player {}){}", rid, a.who.name,
                                 a.m.id, a.interest, a.witnesses.size(), withPlayer ? "there" : "not there",
                                 (s->second.part.empty() ? std::string() : fmt::format("; the teller: {}", s->second.part)) +
                                 (absentList.empty() ? std::string() : fmt::format("; names {}, who {} there", absentList, absent.size() == 1 ? "wasn't" : "weren't")) +
                                     (thereList.empty() ? std::string() : fmt::format("; names {}, whom the writer puts there", thereList)) +
                                     (due ? fmt::format("; a plan ({}), so stale from day {:.2f}", s->second.plan, *due)
                                      : s->second.plan.empty() || s->second.plan.starts_with("no")
                                          ? std::string()
                                          : fmt::format("; a plan with no day to it ({}), so fresh as long as any other", s->second.plan)));
                    MarkScreened(a.m.id, "seeded", rid, a.who.uuid, a.m.events, fmt::format("interest {:.2f}, spread {:.2f}, tell {}", a.interest, a.spread, a.everything ? "everything" : "gist"), now, a.m.day);
                    MarkFolded(a, "same_event", rid, "", now);
                    for (const auto& [f, mills] : a.witnesses) Rumours::Reinforce(rid, mills, f, now, true);
                    if (Settings::RememberTelling()) RememberTelling(a, rid, s->second.telling, now);
                }
            }
        }

        // ---- The sweep ----

        /** Whether a memory that came back for someone is their own. SkyrimNet's identity links share memories
         *  between two selves, and it hands them all out alike: those of a virtual NPC (a god, a talking sword, a
         *  voice in their head), and through it those of everyone else linked to it. Told as this person's own
         *  they'd be nonsense, and a real owner is asked for theirs in their own turn. What someone remembers from
         *  before they were renamed is theirs, and an earlier self has the same form. Another person has a
         *  different one, and a virtual NPC none. */
        bool IsTheirs(std::uint64_t owner, const Person& p) {
            if (!owner || owner == p.uuid) return true;
            const auto form = SkyrimNet::FormOf(owner);
            return form && (form == p.form || form == SkyrimNet::FormOf(p.uuid));
        }

        /** Take up to `limit` unscreened memories from a query's rows into p.memories, newest (or most
         *  important) first as the query ordered them. A memory of a happening that's already a rumour
         *  reinforces it instead, with no call. Returns how many did. With `distinct`, each of the
         *  `limit` is from its own stretch of time; a memory near one taken goes along with it. */
        int Collect(Person& p, const std::string& raw, std::size_t limit, double now, bool distinct = false) {
            const auto rows = json::parse(raw, nullptr, false);
            if (!rows.is_array()) return 0;
            {
                std::lock_guard lk(g_lock);
                if (!rows.empty() && !std::exchange(g_rowLogged, true)) {
                    logger::info("Harvest: first memory row, as SkyrimNet gives it: {}", rows.front().dump().substr(0, 1500));
                }
            }
            int matched = 0, notTheirs = 0;
            for (const auto& row : rows) {
                if (p.memories.size() >= limit && !distinct) break;
                if (!row.is_object()) continue;
                Memory m;
                m.id = row.value("id", std::int64_t{ 0 });
                m.text = row.value("content", std::string{});
                m.importance = row.value("importance_score", 0.0);
                if (row.contains("game_time") && row["game_time"].is_number()) m.day = row["game_time"].get<double>() / 86400.0;
                if (!m.id || Trim(m.text).empty()) continue;
                // A diary entry is someone's own summary, not something that happened.
                if (m.text.rfind("Diary Entry:", 0) == 0) continue;
                if (HasTag(row, kOwnTag)) continue;
                {
                    std::lock_guard lk(g_lock);
                    if (g_screened.contains(m.id)) continue;
                }
                const auto owner = row.find("actor_uuid");
                if (owner != row.end() && owner->is_number_integer() && !IsTheirs(owner->get<std::uint64_t>(), p)) {
                    ++notTheirs;  // not marked as screened: its owner may be next
                    continue;
                }
                m.events = Numbers<std::int64_t>(row, "related_event_ids");
                m.related = Numbers<std::uint64_t>(row, "related_actors");

                // Another witness's memory of a happening that's already a rumour: theirs too, no call needed.
                // One of hearing it told is screening's to say, as there may be more in it.
                std::int32_t known = 0;
                bool         byTime = false;
                {
                    std::lock_guard lk(g_lock);
                    for (auto e : m.events) {
                        if (auto it = g_eventRumour.find(e); it != g_eventRumour.end()) {
                            known = it->second;
                            break;
                        }
                    }
                    // Or another of their own memories from the same stretch of time became one.
                    if (auto it = g_ownerRumours.find(p.uuid); !known && m.day >= 0.0 && it != g_ownerRumours.end()) {
                        for (const auto& [rid, day] : it->second) {
                            if (std::abs(day - m.day) <= kSameStretchDays) {
                                known = rid;
                                byTime = true;
                                break;
                            }
                        }
                    }
                }
                if (known && Rumours::IsLive(known)) {
                    logger::info("Harvest: {}'s memory {} is of the happening behind rumour #{}{}", p.name, m.id, known,
                                 byTime ? " (from the same stretch of time)" : "");
                    Rumours::Reinforce(known, p.mills, p.form, now, true);  // their memory of the happening itself
                    MarkScreened(m.id, "same_event", known, p.uuid, m.events, "", now, m.day);
                    ++matched;
                    continue;
                }
                if (distinct) {
                    auto near = std::find_if(p.memories.begin(), p.memories.end(), [&](const Memory& t) { return t.Near(m.day); });
                    if (near != p.memories.end()) {
                        near->stretchIds.push_back({ m.id, m.day });
                        near->stretchTexts.push_back(m.text);
                        continue;
                    }
                    if (p.memories.size() >= limit) continue;
                }
                p.memories.push_back(std::move(m));
            }
            if (notTheirs) {
                logger::info("Harvest: left out {} memories that SkyrimNet shares with {} but are someone else's", notTheirs, p.name);
            }
            std::lock_guard lk(g_lock);
            for (const auto& m : p.memories) {  // in hand; not fetched again meanwhile
                g_screened.insert(m.id);
                for (const auto& [id, day] : m.stretchIds) g_screened.insert(id);
            }
            return matched;
        }

        void Sweep(unsigned gen, double now) {
            auto set = Mills::Current();
            if (!set) return;
            const double window = Settings::HarvestWindowDays();
            const auto   raw = SkyrimNet::ActorEngagement(kEngagementMax, window * 86400.0, 7 * 86400.0);
            const auto   rows = json::parse(raw, nullptr, false);
            if (!rows.is_array()) {
                logger::warn("Harvest: SkyrimNet's actor engagement wasn't a list: {}", raw.substr(0, 300));
                return;
            }
            {
                std::lock_guard lk(g_lock);
                if (!rows.empty() && !std::exchange(g_engagementLogged, true)) {
                    logger::info("Harvest: first engagement row, as SkyrimNet gives it: {}", rows.front().dump().substr(0, 800));
                }
            }

            // Everyone with memories at all, most recently important first. The engagement
            // figures only order the list: what counts is what the memory query finds.
            struct Lead {
                RE::FormID form;
                double     shortTerm, mediumTerm, total;
            };
            std::vector<Lead> leads;
            for (const auto& row : rows) {
                if (!row.is_object()) continue;
                const auto form = static_cast<RE::FormID>(row.value("formId", std::uint64_t{ 0 }));
                // No form: a virtual NPC, or someone long gone.
                if (!form || form == kPlayer || row.value("memoryCount", 0) <= 0) continue;
                leads.push_back({ form, row.value("recentMemoryImportanceShort", 0.0), row.value("recentMemoryImportanceMedium", 0.0),
                                  row.value("totalMemoryImportance", 0.0) });
            }
            std::sort(leads.begin(), leads.end(), [](const Lead& a, const Lead& b) {
                if (a.shortTerm != b.shortTerm) return a.shortTerm > b.shortTerm;
                if (a.mediumTerm != b.mediumTerm) return a.mediumTerm > b.mediumTerm;
                return a.total > b.total;
            });

            const auto          maxPeople = static_cast<std::size_t>(Settings::HarvestMaxActors());
            const auto          perActor = static_cast<std::size_t>(Settings::HarvestMemoriesPerActor());
            std::vector<Person> people;
            int                 sameEvent = 0, following = 0, homeless = 0, unknown = 0, nothingNew = 0, dead = 0, never = 0;
            // SkyrimNet may name the base form; its memories and our mills want the reference it last saw.
            std::vector<std::uint64_t> uuids;
            std::vector<Whom>          whom;
            for (const auto& lead : leads) {
                const auto uuid = SkyrimNet::UUIDOf(lead.form);
                const auto seen = uuid ? SkyrimNet::FormOf(uuid) : 0;
                uuids.push_back(uuid);
                whom.push_back({ seen ? seen : lead.form, lead.form });
            }
            const auto live = Look(gen, whom);
            if (!live) return;
            for (std::size_t i = 0; i < leads.size(); ++i) {
                if (people.size() >= maxPeople) break;
                const auto  formId = whom[i].form;
                const auto& l = (*live)[i];
                // The dead start no talk, however recent their memories.
                if (l.dead && Settings::HarvestSkipDead()) {
                    ++dead;
                    continue;
                }
                // Following the player: their stories wait until they're dismissed and settled (stage 4b).
                // Dismissed but not settled yet: the same wait, and then their time away all at once.
                if (l.following || (l.base && Placements::Unsettled(l.base))) {
                    ++following;
                    continue;
                }
                Person p;
                p.form = formId;
                p.uuid = uuids[i];
                p.name = l.name;
                if (!p.uuid || p.name.empty()) {
                    ++unknown;
                    continue;
                }
                p.mills = l.mills;
                if (p.mills.empty()) {  // no home to start talk in
                    ++homeless;
                    continue;
                }
                if (Never::For(formId, l.base) & Never::kStart) {  // gossips.ini [Never]
                    ++never;
                    continue;
                }
                p.gossip = GossipOf(*set, formId, l.base);

                SkyrimNet::MemoryFilter f;
                f.maxCount = static_cast<int>(perActor * 3);
                f.minImportance = static_cast<float>(std::max(0.0, Settings::ImportanceFloor() - Settings::GossipFloorBonus() * p.gossip));
                f.afterSeconds = (now - window) * 86400.0;
                f.beforeSeconds = now * 86400.0;
                const auto found = SkyrimNet::QueryMemories(formId, f);
                if (gen != g_generation) return;  // the save closed: these memories aren't the next one's
                sameEvent += Collect(p, found, perActor, now);
                if (p.memories.empty()) {
                    ++nothingNew;
                    continue;
                }
                p.known = Rumours::KnownBy(formId, p.mills, now, kMaxKnown);
                people.push_back(std::move(p));
            }

            std::size_t count = 0;
            for (const auto& p : people) count += p.memories.size();
            logger::info("Harvest: day {:.2f}: {} new memories from {} people to screen; of {} SkyrimNet listed, {} following, {} in no "
                         "mill, {} unknown, {} with nothing new above the floor{}",
                         now, count, people.size(), leads.size(), following, homeless, unknown, nothingNew,
                         (sameEvent ? fmt::format("; {} matched to a rumour by event", sameEvent) : std::string()) +
                             (dead ? fmt::format("; {} dead, skipped", dead) : std::string()) +
                             (never ? fmt::format("; {} never start talk (gossips.ini)", never) : std::string()));
            for (const auto& p : people) Screen(gen, p);
        }

        /** A settled follower's time away (ADR-001, "Dismissed followers"): their most important memories
         *  from joining to leaving, screened as stories they've brought home, in the mills where they live now. */
        void Catchups(unsigned gen, double now) {
            auto list = Placements::TakeCatchups();
            if (list.empty()) return;
            auto set = Mills::Current();
            if (!set) return;
            const auto max = static_cast<std::size_t>(Settings::FollowerHarvestMax());
            const auto perCall = static_cast<std::size_t>(Settings::HarvestMemoriesPerActor());
            std::vector<Whom> whom;
            for (const auto& c : list) whom.push_back({ c.ref });
            const auto live = Look(gen, whom);
            if (!live) return;
            for (std::size_t n = 0; n < list.size(); ++n) {
                const auto& c = list[n];
                const auto& l = (*live)[n];
                Person      p;
                p.form = c.ref;
                p.uuid = SkyrimNet::UUIDOf(c.ref);
                p.name = l.name;
                p.mills = l.mills;
                const bool dead = l.dead && Settings::HarvestSkipDead();
                const bool never = Never::For(c.ref, l.base) & Never::kStart;
                if (!p.uuid || p.name.empty() || p.mills.empty() || max == 0 || dead || never) {
                    logger::info("Harvest: {}'s time away isn't harvested ({})", p.name.empty() ? fmt::format("{:08X}", c.ref) : p.name,
                                 max == 0          ? "turned off"
                                 : dead            ? "they have died"
                                 : never           ? "they never start talk: gossips.ini"
                                 : p.mills.empty() ? "they live in no mill"
                                                   : "SkyrimNet doesn't know them");
                    continue;
                }
                p.gossip = GossipOf(*set, c.ref, l.base);
                p.back = true;

                SkyrimNet::MemoryFilter f;
                f.maxCount = static_cast<int>(max * 3);
                f.minImportance = static_cast<float>(std::max(0.0, Settings::ImportanceFloor() - Settings::GossipFloorBonus() * p.gossip));
                f.afterSeconds = c.joined ? *c.joined * 86400.0 : 0.0;
                f.beforeSeconds = c.dismissed * 86400.0;
                f.byImportance = true;
                const auto  found = SkyrimNet::QueryMemories(c.ref, f);
                if (gen != g_generation) return;
                const int   matched = Collect(p, found, max, now, true);
                std::size_t along = 0;
                for (const auto& m : p.memories) along += m.stretchIds.size();
                logger::info("Harvest: {} is back from travelling with the player: {} memories from {} to day {:.2f} to screen{}{}", p.name,
                             p.memories.size(), c.joined ? fmt::format("day {:.2f}", *c.joined) : std::string("their first"), c.dismissed,
                             along ? fmt::format(", with {} more from the same stretches of time", along) : "",
                             matched ? fmt::format(", {} matched to a rumour by event", matched) : "");
                if (p.memories.empty()) continue;

                // One request per few memories, as for anyone.
                p.known = Rumours::KnownBy(c.ref, p.mills, now, kMaxKnown);
                std::vector<Memory> all = std::move(p.memories);
                for (std::size_t i = 0; i < all.size(); i += perCall) {
                    Person chunk = p;
                    chunk.memories.assign(all.begin() + i, all.begin() + std::min(all.size(), i + perCall));
                    Screen(gen, chunk);
                }
            }
        }
    }

    void Load() {
        std::unordered_set<std::int64_t>               screened;
        decltype(g_eventRumour)                        events;
        decltype(g_ownerRumours)                       owners;
        std::set<std::pair<std::int32_t, std::uint64_t>>     wereThere;  // rumour, SkyrimNet UUID
        /** A screened memory that is of a rumour, one way or another. */
        struct Row {
            std::int64_t              memory = 0;
            std::int32_t              rumour = 0;
            std::uint64_t             actor = 0;
            double                    day = -1.0;
            std::string               verdict;
            bool                      judged = false;  // by the model, not matched to it
            std::vector<std::int64_t> events;
            bool                      there = false;
        };
        std::vector<Row> rows;
        Database::With([&](sqlite3* db) {
            sqlite3_stmt* st = nullptr;
            if (sqlite3_prepare_v2(db, "SELECT memory_id, rumour_id, events, actor, memory_day, verdict, detail FROM screened;", -1, &st, nullptr) !=
                SQLITE_OK) {
                return;
            }
            while (sqlite3_step(st) == SQLITE_ROW) {
                screened.insert(sqlite3_column_int64(st, 0));
                const auto rid = sqlite3_column_int(st, 1);
                auto*      actor = reinterpret_cast<const char*>(sqlite3_column_text(st, 3));
                auto*      verdict = reinterpret_cast<const char*>(sqlite3_column_text(st, 5));
                if (!rid || !verdict) continue;
                Row row;
                row.memory = sqlite3_column_int64(st, 0);
                row.rumour = rid;
                row.verdict = verdict;
                auto* detail = reinterpret_cast<const char*>(sqlite3_column_text(st, 6));
                row.judged = detail && *detail;
                if (actor && *actor) {
                    try {
                        row.actor = std::stoull(actor);
                    } catch (...) {
                    }
                }
                if (sqlite3_column_type(st, 4) != SQLITE_NULL) row.day = sqlite3_column_double(st, 4);
                if (auto* text = reinterpret_cast<const char*>(sqlite3_column_text(st, 2))) {
                    if (const auto j = json::parse(text, nullptr, false); j.is_array()) {
                        for (const auto& e : j) {
                            if (e.is_number_integer()) row.events.push_back(e.get<std::int64_t>());
                        }
                    }
                }
                rows.push_back(std::move(row));
            }
            sqlite3_finalize(st);
        });
        // Their memory became the rumour, went into it, or is of telling it: they were there, and the first
        // two say what it is of. "same" is the talk reaching them. Up to 1.4.0 "same_event" was anyone whose
        // memory led back to it through others' (g_eventRumour), so it's only believed where it matches the
        // sources themselves.
        std::set<std::pair<std::int32_t, std::int64_t>> of;  // rumour, event: two can share one
        for (auto& r : rows) {
            const bool source = r.verdict == "seeded";
            const bool folded = r.verdict == "same_event" && r.events.empty();
            r.there = source || folded || r.verdict == "own";
            if (source) {
                for (auto e : r.events) {
                    events[e] = r.rumour;
                    of.insert({ r.rumour, e });
                }
            }
            if ((source || folded) && r.actor && r.day >= 0.0) owners[r.actor].emplace_back(r.rumour, r.day);
        }
        // One lately filed under a rumour that it isn't of was never looked at, and may hold a story of its own.
        const double since = Rumours::Now() - Settings::HarvestWindowDays();
        int          released = 0;
        for (auto& r : rows) {
            if (!r.there && r.verdict == "same_event") {
                r.there = std::any_of(r.events.begin(), r.events.end(), [&](std::int64_t e) { return of.contains({ r.rumour, e }); });
                if (const auto o = owners.find(r.actor); !r.there && r.actor && r.day >= 0.0 && o != owners.end()) {
                    r.there = std::any_of(o->second.begin(), o->second.end(), [&](const auto& x) {
                        return x.first == r.rumour && std::abs(x.second - r.day) <= kSameStretchDays;
                    });
                }
            }
            if (r.there && r.actor) wereThere.insert({ r.rumour, r.actor });
            const bool unread = r.verdict == "same_event" ? !r.there : r.verdict == "same" && !r.judged;
            if (unread && r.day >= since && screened.erase(r.memory)) ++released;
        }
        if (released) {
            logger::info("Harvest: {} memories of the last {:.1f} days were filed under rumours they aren't of, and will be looked at", released,
                         Settings::HarvestWindowDays());
        }
        {
            std::lock_guard lk(g_lock);
            g_screened = std::move(screened);
            g_eventRumour = std::move(events);
            g_ownerRumours = std::move(owners);
            logger::info("Harvest: {} memories screened before in this playthrough", g_screened.size());
        }
        // Rumours from before this was done listed the people who were there as having heard it only,
        // so it came back to them as talk. Rumours::Load has run, so the live ones are known.
        std::vector<std::pair<std::int32_t, RE::FormID>> who;
        for (const auto& [rid, uuid] : wereThere) {
            if (const auto form = SkyrimNet::FormOf(uuid)) who.emplace_back(rid, form);
        }
        // What says someone was there may have gone with a reload, or never have been so.
        Rumours::PruneKnownBetter(wereThere);
        if (const int added = Rumours::AddKnownBetter(who); added > 0) {
            logger::info("Harvest: {} time(s), someone who was there now goes by their own memory of a live rumour, not the talk", added);
        }
    }

    void Reset() {
        std::lock_guard lk(g_lock);
        ++g_generation;
        g_screened.clear();
        g_eventRumour.clear();
        g_ownerRumours.clear();
        g_failures.clear();
        g_lastSweep = -1.0;
        g_screening = 0;
        g_seeding = false;
        g_seedRetryAt = {};
        g_accepted.clear();
        g_screenResults.clear();
        g_seedResults.clear();
    }

    void Pump() {
        if (!Session::IsReady() || !Settings::HarvestEnabled() || SkyrimNet::Version() < 12) return;
        const unsigned gen = g_generation;
        const double   now = Rumours::Now();
        HandleScreenResults(now);
        HandleSeedResults(now);
        StartSeeding(gen);
        {
            std::lock_guard lk(g_lock);
            if (g_screening > 0 || g_seeding) return;
        }
        if (!SkyrimNet::MemoryReady()) {
            static std::atomic<bool> noted = false;
            if (!noted.exchange(true)) logger::info("Harvest: waiting for SkyrimNet's memory system to be ready");
            return;
        }
        // A follower who has just settled doesn't wait for the next sweep.
        Catchups(gen, now);
        {
            std::lock_guard lk(g_lock);
            const double interval = Settings::HarvestIntervalHours() / 24.0;
            if (g_lastSweep >= 0.0 && now >= g_lastSweep && now - g_lastSweep < interval) return;
            g_lastSweep = now;
        }
        Sweep(gen, now);
    }
}
