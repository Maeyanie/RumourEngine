#include "GossipStarter.h"
#include "Api.h"
#include "Delivery.h"
#include "Gossip.h"
#include "Harvest.h"
#include "Mills.h"
#include "Placements.h"
#include "Promote.h"
#include "Quests.h"
#include "Retell.h"
#include "Rumours.h"
#include "Session.h"
#include "Settings.h"
#include "SkyrimNet.h"
#include "Spread.h"
#include "Text.h"

#include <nlohmann/json.hpp>

#include <chrono>
#include <cmath>
#include <algorithm>
#include <map>
#include <set>
#include <unordered_set>
#include <thread>

namespace RumourEngine::GossipStarter {

    namespace {

        using Clock = std::chrono::steady_clock;

        constexpr int    kPollMs = 4000;
        // How long the room must be quiet comes from the settings (Settings.h, "starter.*_seconds"):
        // since anyone's last line (30 s), since any line at all, the party's chatter included, whose
        // speaker may still be saying it (15 s), and since the player's last exchange, as they may be
        // typing or thinking (60 s). Whoever they talked with in the last three minutes is still in
        // that conversation, neither telling nor told.
        constexpr double kConversationSeconds = 180.0;
        constexpr double kSettleSeconds = 30.0;  // after a load, before the first telling
        constexpr int    kSweepEvery = 15;       // polls between retirement sweeps, about a minute
        constexpr float  kEarshot = 1200.0f;     // gossip to player, ~17 m
        constexpr float  kCloseEnough = 400.0f;  // gossip to listener, ~6 m
        constexpr float  kSameFloor = 250.0f;    // |dZ| for either
        constexpr RE::FormID kActorTypeNPC = 0x00013794;

        // What counts as someone speaking. npc_thoughts aren't said aloud.
        constexpr const char* kSpeechEvents =
            "dialogue,dialogue_npc,dialogue_player,dialogue_player_text,dialogue_background,"
            "gamemaster_dialogue,direct_narration";

        std::atomic<bool> g_running = false;

        std::mutex                                   g_lock;
        std::set<std::pair<RE::FormID, std::int32_t>> g_told;  // (gossip, rumour) already passed on
        Clock::time_point                            g_nextAllowed{};

        bool CoolingDown() {
            std::lock_guard lk(g_lock);
            return Clock::now() < g_nextAllowed;
        }

        // ---- Why nobody started a telling: a tally every ten minutes, so a quiet game can be read ----
        std::mutex                 g_whyLock;
        std::map<std::string, int> g_whyCounts;  // reason -> checks that stopped there
        int                        g_whyChecks = 0, g_whyTold = 0;
        std::string                g_whyDetail;  // the last count of the gossips in earshot
        std::chrono::steady_clock::time_point g_whySince{};
        constexpr auto kWhyEvery = std::chrono::minutes(10);

        /** Log the tally if ten minutes have gone by since the last one. Caller holds g_whyLock. */
        void FlushWhyLocked() {
            const auto now = std::chrono::steady_clock::now();
            if (g_whySince.time_since_epoch().count() == 0) g_whySince = now;
            if (now - g_whySince < kWhyEvery) return;
            if (g_whyChecks > 0) {
                std::vector<std::pair<std::string, int>> rows(g_whyCounts.begin(), g_whyCounts.end());
                std::stable_sort(rows.begin(), rows.end(), [](const auto& a, const auto& b) { return a.second > b.second; });
                std::string text;
                for (const auto& [reason, n] : rows) text += fmt::format("{}{} {}", text.empty() ? "" : "; ", n, reason);
                logger::info("Gossip starter, last {} min: {} checks, {} told{}{}{}",
                             std::chrono::duration_cast<std::chrono::minutes>(now - g_whySince).count(), g_whyChecks, g_whyTold,
                             text.empty() ? "" : "; nothing told: ", text,
                             g_whyDetail.empty() ? std::string() : "; last time gossips were in earshot: " + g_whyDetail);
            }
            g_whyCounts.clear();
            g_whyChecks = g_whyTold = 0;
            g_whyDetail.clear();
            g_whySince = now;
        }

        /** Count a check that told nothing, and why. Any thread. */
        void Why(const std::string& reason, const std::string& detail = "") {
            std::lock_guard lk(g_whyLock);
            ++g_whyChecks;
            ++g_whyCounts[reason];
            if (!detail.empty()) g_whyDetail = detail;
            FlushWhyLocked();
        }

        /** Count a check that started a telling. Any thread. */
        void Told() {
            std::lock_guard lk(g_whyLock);
            ++g_whyChecks;
            ++g_whyTold;
            FlushWhyLocked();
        }

        void CoolDown(double seconds) {
            std::lock_guard lk(g_lock);
            g_nextAllowed = Clock::now() + std::chrono::duration_cast<Clock::duration>(std::chrono::duration<double>(seconds));
        }

        /** The room and the player's conversation, from SkyrimNet's recent speech. Worker thread only.
         *  Talk among the player's own party doesn't count: a party that chats all the time would
         *  otherwise keep any gossip from ever starting. That is a party member speaking to nobody in
         *  particular or to another of the party, or to the player when the player hasn't spoken in
         *  the last minute (a remark, not an answer). Everyone else, the player and the GameMaster
         *  count as before. Any line at all, the party's included, holds it off for
         *  starter.speaking_seconds, while its speaker may still be saying it. */
        struct Talk {
            bool                              known = false;     // SkyrimNet could say
            bool                              speaking = false;  // anyone spoke lately, the party too
            bool                              roomBusy = false;  // someone besides the party's chatter spoke lately
            bool                              recent = false;    // the player's conversation, lately
            double                            lastLine = -1.0;   // real seconds since anyone's last line; below 0 if none
            bool                              lastParty = false; // and it was the party's own chatter
            std::unordered_set<std::uint64_t> partners;          // SkyrimNet UUIDs
        };

        Talk RecentTalk(const std::unordered_set<std::uint64_t>& party) {
            Talk         t;
            const double speakingFor = Settings::StarterSpeakingSeconds(), quietFor = Settings::StarterQuietSeconds(),
                         playerFor = Settings::StarterPlayerQuietSeconds();
            const double lookBack = std::max({ kConversationSeconds, speakingFor, quietFor, playerFor });
            if (!SkyrimNet::MemoryReady()) return t;
            const auto player = SkyrimNet::UUIDOf(0x14);
            const auto events = nlohmann::json::parse(SkyrimNet::RecentEvents(100, kSpeechEvents), nullptr, false);
            if (events.is_discarded() || !events.is_array()) return t;
            if (events.empty()) {
                t.known = true;
                return t;
            }
            // As before: when the newest can't say when it was, nothing is known. Asked for on its
            // own, so this doesn't depend on the order the 100 come in.
            const auto latest = nlohmann::json::parse(SkyrimNet::RecentEvents(1, kSpeechEvents), nullptr, false);
            if (latest.is_discarded() || !latest.is_array()) return t;
            if (!latest.empty()) {
                const auto at = latest.front().find("localTime");
                if (at == latest.front().end() || !at->is_number()) return t;
            }
            t.known = true;
            const double now = std::chrono::duration<double>(std::chrono::system_clock::now().time_since_epoch()).count();
            auto         id = [](const nlohmann::json& e, const char* key) -> std::uint64_t {
                const auto it = e.find(key);
                if (it == e.end()) return 0;
                if (it->is_number_unsigned()) return it->get<std::uint64_t>();
                if (it->is_number_integer()) return static_cast<std::uint64_t>(it->get<std::int64_t>());
                return 0;
            };
            // When the player spoke, to tell an answer to them from a remark.
            std::vector<double> playerAt;
            if (player) {
                for (const auto& e : events) {
                    const auto at = e.find("localTime");
                    if (at != e.end() && at->is_number() && id(e, "originatingActor") == player) playerAt.push_back(at->get<double>());
                }
            }
            auto answers = [&](double when) {
                return std::any_of(playerAt.begin(), playerAt.end(), [&](double p) { return when - p >= 0.0 && when - p < playerFor; });
            };
            for (const auto& e : events) {
                const auto at = e.find("localTime");
                if (at == e.end() || !at->is_number()) continue;  // an older one with no time: passed over, as before
                const double when = at->get<double>();
                const double a = std::max(0.0, now - when);       // a clock a moment ahead counts as just now
                if (a > lookBack) continue;
                const auto from = id(e, "originatingActor"), to = id(e, "targetActor");
                const bool withPlayer = player && (from == player || to == player);
                if (withPlayer && a <= kConversationSeconds) {
                    if (from && from != player) t.partners.insert(from);
                    if (to && to != player) t.partners.insert(to);
                }
                const bool partyChatter = from && party.contains(from) &&
                                          (to == 0 || party.contains(to) || (to == player && !answers(when)));
                if (t.lastLine < 0.0 || a < t.lastLine) {
                    t.lastLine = a;
                    t.lastParty = partyChatter;
                }
                if (a < speakingFor) t.speaking = true;
                if (partyChatter) continue;
                if (a < quietFor) t.roomBusy = true;
                if (withPlayer && a < playerFor) t.recent = true;
            }
            return t;
        }

        bool Allowed(Settings::TellWhere rule, const Mills::MillSet& set, RE::BGSLocation* here) {
            switch (rule) {
            case Settings::TellWhere::Never: return false;
            case Settings::TellWhere::Anywhere: return true;
            case Settings::TellWhere::Towns: return here && set.LocationIs(here->GetFormID(), Mills::kSettlement);
            case Settings::TellWhere::Taverns: return here && set.LocationIs(here->GetFormID(), Mills::kInn);
            }
            return false;
        }

        std::string NameOf(RE::Actor* a) {
            return Text::FromGame(a ? a->GetDisplayFullName() : nullptr);
        }

        /** The game's IsTalking condition: a voice line of theirs is playing. Main thread only. */
        bool IsTalking(RE::Actor* a) {
            if (!a) return false;
            RE::TESConditionItem item;
            item.data.object = RE::CONDITIONITEMOBJECT::kSelf;
            item.data.functionData.function = RE::FUNCTION_DATA::FunctionID::kIsTalking;
            item.data.flags.opCode = RE::CONDITION_ITEM_DATA::OpCode::kEqualTo;
            item.data.comparisonValue.f = 1.0f;
            RE::ConditionCheckParams params(a, a);
            return item(params);
        }

        /** What the worker read of the recent talk, for the log of a telling. */
        struct LastLine {
            double seconds = -1.0;  // since anyone's last line; below 0 if none
            bool   party = false;   // it was the party's own chatter
        };

        void Tick(const std::unordered_set<std::uint64_t>& talkingWithPlayer, LastLine last) {
            if (!g_running || !Session::IsReady() || !Settings::StarterEnabled() || CoolingDown()) return;
            if (!SkyrimNet::CanRegisterEvents()) return;
            auto set = Mills::Current();
            if (!set) return;

            auto* ui = RE::UI::GetSingleton();
            if (!ui || ui->GameIsPaused() || ui->IsMenuOpen(RE::DialogueMenu::MENU_NAME)) {
                Why("paused, or a menu or dialogue is open");
                return;
            }
            auto* player = RE::PlayerCharacter::GetSingleton();
            if (!player || !player->Is3DLoaded() || player->IsInCombat()) {
                Why("the player is in combat or not loaded");
                return;
            }
            auto* playerCell = player->GetParentCell();
            if (!playerCell) return;
            const bool interior = playerCell->IsInteriorCell();
            auto*      playerWorld = player->GetWorldspace();
            const auto playerPos = player->GetPosition();
            auto*      here = player->GetCurrentLocation();

            const bool mayTellPlayer = Allowed(Settings::TellPlayer(), *set, here) && !Delivery::InIntimateScene(player);
            const bool mayTellParty = Allowed(Settings::TellParty(), *set, here);
            auto*      kwNPC = RE::TESForm::LookupByID<RE::BGSKeyword>(kActorTypeNPC);

            // Somebody who could be talking: here with us, at ease, and free.
            auto available = [&](RE::Actor* a) {
                if (!a || a == player || a->IsDead() || a->IsDisabled() || !a->Is3DLoaded()) return false;
                if (interior ? a->GetParentCell() != playerCell : a->GetWorldspace() != playerWorld) return false;
                if (kwNPC && !a->HasKeyword(kwNPC)) return false;
                if (a->IsChild() || a->IsInCombat() || a->IsHostileToActor(player)) return false;
                if (a->GetCurrentScene()) return false;  // a vanilla scene is already a conversation
                if (Delivery::InIntimateScene(a)) return false;
                // Still in a conversation with the player, quiet or not.
                if (!talkingWithPlayer.empty() && talkingWithPlayer.contains(SkyrimNet::UUIDOf(a->GetFormID()))) return false;
                if (auto* state = a->AsActorState(); state && state->GetSitSleepState() == RE::SIT_SLEEP_STATE::kIsSleeping) {
                    return false;
                }
                return !SkyrimNet::IsActorBusy(a->GetFormID());
            };

            struct Near {
                RE::Actor*   actor;
                RE::NiPoint3 pos;
                float        toPlayer;
                bool         party;
            };
            std::vector<Near> nearby;
            if (auto* lists = RE::ProcessLists::GetSingleton()) {
                for (auto& handle : lists->highActorHandles) {
                    auto a = handle.get();
                    if (!a || !available(a.get())) continue;
                    const auto pos = a->GetPosition();
                    if (std::fabs(pos.z - playerPos.z) > kSameFloor) continue;
                    const float d = pos.GetDistance(playerPos);
                    if (d <= kEarshot + kCloseEnough) nearby.push_back({ a.get(), pos, d, Delivery::InPlayersCompany(a.get()) });
                }
            }
            if (nearby.empty()) {
                Why("nobody free to talk near the player");
                return;
            }
            // Nobody starts over someone still speaking: the player, anyone who could hear the telling,
            // or whoever might be told it. (The worker's starter.speaking_seconds cover a line SkyrimNet
            // logged; this covers one it hasn't, or one longer than that.)
            const float hearing = kEarshot + kCloseEnough;
            bool        talking = IsTalking(player);
            if (!talking) {
                if (auto* lists = RE::ProcessLists::GetSingleton()) {
                    for (auto& handle : lists->highActorHandles) {
                        auto a = handle.get();
                        if (!a || a->IsDead() || !a->Is3DLoaded()) continue;
                        if (interior ? a->GetParentCell() != playerCell : a->GetWorldspace() != playerWorld) continue;
                        if (a->GetPosition().GetDistance(playerPos) > hearing) continue;
                        if (IsTalking(a.get())) {
                            talking = true;
                            break;
                        }
                    }
                }
            }
            if (talking) {
                Why("someone near the player is speaking (IsTalking)");
                return;
            }
            std::sort(nearby.begin(), nearby.end(), [](const Near& x, const Near& y) { return x.toPlayer < y.toPlayer; });

            const double now = Rumours::Now();
            int inEarshot = 0, notGossips = 0, nothingToTell = 0, alreadyTold = 0, noListener = 0;
            for (const auto& g : nearby) {
                if (g.toPlayer > kEarshot) break;  // sorted: nobody further is in earshot
                if (g.party) continue;             // the party is in no mill
                ++inEarshot;
                const auto picks = Delivery::PickTellings(g.actor, now);
                if (picks.empty()) {
                    ++(Delivery::GossipScore(g.actor) < Settings::MinTellerScore() ? notGossips : nothingToTell);
                    continue;
                }
                // Their first item may not be tellable here (told already, or nobody close it may go
                // to): then the next. Only the first is marked in their bio, so a later one is named in
                // the narration.
                int* outcome = nullptr;  // why this gossip told nothing: the last candidate's reason, counted once
                for (std::size_t pi = 0; pi < picks.size(); ++pi) {
                    const Rumours::Heard* pick = &picks[pi];
                    const bool            later = pi > 0;
                    {
                        std::lock_guard lk(g_lock);
                        if (g_told.contains({ g.actor->GetFormID(), pick->id })) {
                            outcome = &alreadyTold;
                            continue;
                        }
                    }

                    // Someone this version still names, by reference or base.
                    auto named = [&](RE::Actor* l) {
                        const auto* base = l->GetActorBase();
                        return std::any_of(pick->named.begin(), pick->named.end(), [&](RE::FormID f) {
                            return f && (f == l->GetFormID() || (base && f == base->GetFormID()));
                        });
                    };

                    // Whom to tell: someone who hasn't heard it, else anyone; the nearest of those. What
                    // the teller was there for isn't told to anyone who was in it with them.
                    RE::Actor* listener = nullptr;
                    bool       listenerHeard = true;
                    float      best = kCloseEnough;
                    auto consider = [&](RE::Actor* l, const RE::NiPoint3& pos) {
                        if (std::fabs(pos.z - g.pos.z) > kSameFloor) return;
                        const float d = pos.GetDistance(g.pos);
                        if (d > kCloseEnough) return;
                        if (pick->firstHand && named(l)) return;
                        const bool heard = Rumours::HasHeard(pick->id, l->GetFormID());
                        if (listener && (heard > listenerHeard || (heard == listenerHeard && d >= best))) return;
                        listener = l;
                        listenerHeard = heard;
                        best = d;
                    };
                    for (const auto& l : nearby) {
                        if (l.actor == g.actor || (l.party && !mayTellParty)) continue;
                        consider(l.actor, l.pos);
                    }
                    if (mayTellPlayer) consider(player, playerPos);
                    if (!listener) {
                        outcome = &noListener;
                        continue;
                    }

                    const std::string gn = NameOf(g.actor);
                    const std::string ln = NameOf(listener);
                    if (gn.empty() || ln.empty()) {
                        outcome = &noListener;
                        continue;
                    }

                    // Asked, not told, when the listener is someone this version still names. What the
                    // teller was there for is told as theirs; the story itself is in their bio.
                    const bool        ask = !pick->firstHand && named(listener);
                    const std::string place = Delivery::PlaceOf(pick->mill);
                    const std::string narration =
                        pick->firstHand ? gn + " turns to " + ln + " to tell them about something " + gn + " was there for" +
                                              (later ? ": " + pick->text : std::string("."))
                        : ask ? gn + " turns to " + ln + " to ask whether it's true, what people in " + place + " are saying about " +
                                    (listener == player ? std::string("them") : ln) + ": " + pick->text
                              : gn + " turns to " + ln + " to pass on some of the talk going round " + place +
                                    (later ? ": " + pick->text : std::string("."));

                    // Party members who may not be told are left out of the audience too, so
                    // SkyrimNet doesn't pick them to answer what they overheard.
                    std::vector<RE::FormID> audience;
                    std::vector<RE::FormID> earshot{ player->GetFormID() };
                    std::vector<RE::FormID> carriers;  // who may take it home: in earshot, and not travelling with us
                    const bool              restrict = !mayTellParty && std::any_of(nearby.begin(), nearby.end(), [](auto& n) { return n.party; });
                    for (const auto& n : nearby) {
                        if (n.pos.GetDistance(g.pos) > kEarshot) continue;
                        if (n.party && !mayTellParty) continue;
                        earshot.push_back(n.actor->GetFormID());
                        if (!n.party && n.actor != g.actor) carriers.push_back(n.actor->GetFormID());
                    }
                    if (restrict) audience = earshot;

                    const int id = SkyrimNet::RegisterEvent("direct_narration", narration, g.actor->GetFormID(),
                                                            listener->GetFormID(), audience);
                    {
                        std::lock_guard lk(g_lock);
                        g_told.insert({ g.actor->GetFormID(), pick->id });
                    }
                    // Cool down either way: a refusal tried again every few seconds would only fill the log.
                    CoolDown(Settings::StarterCooldownSeconds());
                    if (id != 0) {
                        Told();
                        Rumours::NoteAiring(pick->id, pick->mill, g.actor->GetFormID(), listener->GetFormID(), earshot, now);
                        logger::info("Gossip: {} ({:08X}) {} rumour #{} {} {} ({:08X}), {:.0f}u from the player{}{}: {}", gn,
                                     g.actor->GetFormID(),
                                     ask              ? "asks about"
                                     : pick->own      ? "tells, in their own words,"
                                     : pick->firstHand ? "tells, as someone who was there,"
                                                      : "passes on",
                                     pick->id, ask ? "with" : "to", ln,
                                     listener->GetFormID(), g.toPlayer, restrict ? ", party left out" : "",
                                     last.seconds < 0.0 ? std::string()
                                                        : fmt::format(", {:.0f} s after the last line ({})", last.seconds,
                                                                      last.party ? "the party's chatter" : "anyone else's"),
                                     pick->text.substr(0, 120));
                        // Anyone who overheard it and lives elsewhere takes it home.
                        Rumours::CarryHome(pick->id, pick->mill, carriers, now);
                    } else {
                        Why("SkyrimNet refused the telling");
                        logger::warn("Gossip: SkyrimNet stored nothing for '{}' -- event type disabled or filtered?", narration);
                    }
                    return;
                }
                if (outcome) ++*outcome;
            }
            if (inEarshot == 0) {
                Why("nobody outside the party within earshot of the player");
            } else {
                Why("gossips in earshot, but none could tell",
                    fmt::format("{} within earshot: {} not gossips (below {:.2f}), {} gossips with nothing fresh to tell, "
                                "{} had told theirs already, {} had nobody close to tell",
                                inEarshot, notGossips, Settings::MinTellerScore(), nothingToTell, alreadyTold, noListener));
            }
        }

        void WorkerLoop() {
            int polls = 0;
            while (g_running) {
                std::this_thread::sleep_for(std::chrono::milliseconds(kPollMs));
                if (!g_running) break;
                // An exception left to escape this thread would end the game, so a pass that throws is
                // logged and skipped instead.
                try {
                    Settings::Refresh();
                    if (!Session::IsReady()) continue;
                    Api::PollInbox();
                    Spread::Tick();
                    Retell::Pump();
                    Placements::Pump();
                    Harvest::Pump();
                    Gossip::Pump();
                    Promote::Pump();
                    Quests::Pump();
                    if (++polls % kSweepEvery == 0) Rumours::Sweep(Rumours::Now());
                    auto* task = SKSE::GetTaskInterface();
                    if (!task) continue;
                    // Who is following, whatever the starter is doing: the harvest, the bios and
                    // quest endings all go by it.
                    task->AddTask([]() { Delivery::WatchParty(); });
                    if (!Settings::StarterEnabled()) continue;
                    if (CoolingDown()) {
                        Why("cooling down after the last telling");
                        continue;
                    }
                    const auto                        partyList = Delivery::PartyUUIDs();
                    std::unordered_set<std::uint64_t> party(partyList.begin(), partyList.end());
                    auto talk = RecentTalk(party);
                    if (!talk.known) {
                        Why("SkyrimNet couldn't say who spoke lately");
                        continue;
                    }
                    if (talk.speaking) {
                        Why(fmt::format("someone spoke in the last {:.0f} seconds, the party included", Settings::StarterSpeakingSeconds()));
                        continue;
                    }
                    if (talk.roomBusy) {
                        Why(fmt::format("someone spoke in the last {:.0f} seconds (party chatter aside)", Settings::StarterQuietSeconds()));
                        continue;
                    }
                    if (talk.recent) {
                        Why(fmt::format("the player spoke or was answered in the last {:.0f} seconds", Settings::StarterPlayerQuietSeconds()));
                        continue;
                    }
                    const LastLine last{ talk.lastLine, talk.lastParty };
                    task->AddTask([partners = std::move(talk.partners), last]() { Tick(partners, last); });
                } catch (const std::exception& e) {
                    static int failures = 0;
                    if (++failures <= 20) logger::error("RumourEngine: a pass of its worker failed and was skipped: {}", e.what());
                } catch (...) {
                    static int failures = 0;
                    if (++failures <= 20) logger::error("RumourEngine: a pass of its worker failed and was skipped");
                }
            }
        }
    }

    void Start() {
        bool expected = false;
        if (!g_running.compare_exchange_strong(expected, true)) return;
        // Detached: a joinable thread still alive at exit would abort the game on quit.
        std::thread(WorkerLoop).detach();
        logger::info("GossipStarter: started (poll {} ms)", kPollMs);
    }

    void Stop() { g_running = false; }

    void Reset() {
        {
            std::lock_guard lk(g_lock);
            g_told.clear();
        }
        CoolDown(kSettleSeconds);
    }
}
