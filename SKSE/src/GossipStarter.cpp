#include "GossipStarter.h"
#include "Api.h"
#include "Delivery.h"
#include "Gossip.h"
#include "Harvest.h"
#include "Mills.h"
#include "Never.h"
#include "OldNews.h"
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
#include <random>
#include <set>
#include <tuple>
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
        // (teller, rumour, person it's about, game hour) a telling was held back for: logged once.
        std::set<std::tuple<RE::FormID, std::int32_t, RE::FormID, std::int64_t>> g_heldLogged;
        // The same, for someone passed over as a listener because it's about them: logged once.
        std::set<std::tuple<RE::FormID, std::int32_t, RE::FormID, std::int64_t>> g_passedLogged;
        Clock::time_point                            g_nextAllowed{};
        // Gossip -> when they last started a telling, old talk included. When, not until when, so that a
        // change to the setting counts at once.
        std::unordered_map<RE::FormID, Clock::time_point> g_lastStarted;
        // Old talk: (promoted rumour, mill) -> the game day its people last talked it over. This session.
        std::map<std::pair<std::int32_t, std::string>, double> g_oldAired;

        /** 0 to 1, for old talk's chance and its choice. Any thread. */
        double Roll() {
            thread_local std::mt19937_64 rng{ std::random_device{}() };
            return std::uniform_real_distribution<double>(0.0, 1.0)(rng);
        }

        bool CoolingDown() {
            std::lock_guard lk(g_lock);
            return Clock::now() < g_nextAllowed;
        }

        // ---- Why nobody started a telling: a tally every ten minutes, so a quiet game can be read ----
        std::mutex                 g_whyLock;
        std::map<std::string, int> g_whyCounts;  // reason -> checks that stopped there
        int                        g_whyChecks = 0, g_whyTold = 0;
        std::string                g_whyDetail;  // the last count of the gossips in earshot
        std::map<std::string, int> g_notFree;    // "Mikael (in a scene: BardSongs)" -> checks they weren't free in
        int                        g_oldCame = 0;  // checks where old talk's chance came up
        std::map<std::string, int> g_oldHeld;      // what kept it from being told then -> how often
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
                // Gossips in earshot who weren't free to start anything, and why: the busiest first.
                std::vector<std::pair<std::string, int>> busy(g_notFree.begin(), g_notFree.end());
                std::stable_sort(busy.begin(), busy.end(), [](const auto& a, const auto& b) { return a.second > b.second; });
                std::string notFree;
                for (std::size_t i = 0; i < busy.size() && i < 6; ++i) {
                    notFree += fmt::format("{}{} in {} check(s)", notFree.empty() ? "" : ", ", busy[i].first, busy[i].second);
                }
                if (busy.size() > 6) notFree += fmt::format(", and {} more", busy.size() - 6);
                // Old talk, when its chance came up: what kept it from being told, the commonest first.
                std::string old;
                if (g_oldCame > 0) {
                    std::vector<std::pair<std::string, int>> held(g_oldHeld.begin(), g_oldHeld.end());
                    std::stable_sort(held.begin(), held.end(), [](const auto& a, const auto& b) { return a.second > b.second; });
                    for (std::size_t i = 0; i < held.size() && i < 6; ++i) {
                        old += fmt::format("{}{} in {}", old.empty() ? ": " : ", ", held[i].first, held[i].second);
                    }
                    old = fmt::format("; old talk came up {} time(s){}", g_oldCame, old);
                }
                logger::info("Gossip starter, last {} min: {} checks, {} told{}{}{}{}{}",
                             std::chrono::duration_cast<std::chrono::minutes>(now - g_whySince).count(), g_whyChecks, g_whyTold,
                             text.empty() ? "" : "; nothing told: ", text,
                             g_whyDetail.empty() ? std::string() : "; last time gossips were in earshot: " + g_whyDetail,
                             notFree.empty() ? std::string() : "; gossips in earshot who weren't free: " + notFree, old);
            }
            g_oldCame = 0;
            g_oldHeld.clear();
            g_notFree.clear();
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

        /** A gossip in earshot who wasn't free to start a telling, and why. Main thread. */
        void NotFree(const std::string& who) {
            std::lock_guard lk(g_whyLock);
            ++g_notFree[who];
        }

        /** Old talk's chance came up on this check; `held` is what kept it from being told, or empty. Any thread. */
        void OldCame(const std::string& held) {
            std::lock_guard lk(g_whyLock);
            ++g_oldCame;
            if (!held.empty()) ++g_oldHeld[held];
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

        void NoteStarted(RE::FormID gossip) {
            std::lock_guard lk(g_lock);
            g_lastStarted[gossip] = Clock::now();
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

        /** A roll in [0, 1) that stays the same for this teller, rumour and person for a game hour, so
         *  that checks every few seconds don't wear a hold-back down. */
        double HoldRoll(RE::FormID teller, std::int32_t id, RE::FormID subject, std::int64_t hour) {
            std::uint64_t x = (static_cast<std::uint64_t>(teller) << 32) ^ subject;
            x ^= static_cast<std::uint64_t>(static_cast<std::uint32_t>(id)) * 0x9E3779B97F4A7C15ull;
            x ^= static_cast<std::uint64_t>(hour) * 0xC2B2AE3D27D4EB4Full;
            x += 0x9E3779B97F4A7C15ull;  // splitmix64
            x = (x ^ (x >> 30)) * 0xBF58476D1CE4E5B9ull;
            x = (x ^ (x >> 27)) * 0x94D049BB133111EBull;
            x ^= x >> 31;
            return static_cast<double>(x >> 11) * (1.0 / 9007199254740992.0);
        }

        /** How careful a teller is about being overheard, 0 to 1: 1 at the score to start a telling,
         *  0 at starter.same_table_score and above. */
        double Caution(double gossip) {
            const double low = Settings::MinTellerScore(), top = Settings::SameTableScore();
            if (top <= low) return 0.0;
            return std::clamp((top - gossip) / (top - low), 0.0, 1.0);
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
            // Somebody who could be talking: here with us, a grown NPC, and at ease...
            auto present = [&](RE::Actor* a) {
                if (!a || a == player || a->IsDead() || a->IsDisabled() || !a->Is3DLoaded()) return false;
                if (interior ? a->GetParentCell() != playerCell : a->GetWorldspace() != playerWorld) return false;
                if (kwNPC && !a->HasKeyword(kwNPC)) return false;
                return !(a->IsChild() || a->IsInCombat() || a->IsHostileToActor(player));
            };
            // ...and free, or why not (for the tally: a gossip who never speaks up is otherwise a mystery).
            auto busy = [&](RE::Actor* a) -> std::string {
                if (const auto* scene = a->GetCurrentScene()) {  // a vanilla scene is already a conversation
                    const char* quest = scene->parentQuest ? scene->parentQuest->GetFormEditorID() : nullptr;
                    return quest && *quest ? fmt::format("in a scene: {}", quest) : std::string("in a scene");
                }
                if (Delivery::InIntimateScene(a)) return "in an intimate scene";
                // Still in a conversation with the player, quiet or not.
                if (!talkingWithPlayer.empty() && talkingWithPlayer.contains(SkyrimNet::UUIDOf(a->GetFormID()))) {
                    return "talking with the player";
                }
                if (auto* state = a->AsActorState(); state && state->GetSitSleepState() == RE::SIT_SLEEP_STATE::kIsSleeping) {
                    return "asleep";
                }
                if (SkyrimNet::IsActorBusy(a->GetFormID())) return "busy, by SkyrimNet";
                return {};
            };

            struct Near {
                RE::Actor*   actor;
                RE::NiPoint3 pos;
                float        toPlayer;
                bool         party;
                unsigned     never;  // what gossips.ini [Never] keeps them from
            };
            std::vector<Near> nearby;
            // Awake but taken up with something: they start nothing and aren't told anything, but they hear it.
            std::vector<std::pair<RE::Actor*, RE::NiPoint3>> occupied;
            if (auto* lists = RE::ProcessLists::GetSingleton()) {
                for (auto& handle : lists->highActorHandles) {
                    auto a = handle.get();
                    if (!a || !present(a.get())) continue;
                    const auto pos = a->GetPosition();
                    if (std::fabs(pos.z - playerPos.z) > kSameFloor) continue;
                    const float d = pos.GetDistance(playerPos);
                    if (d > kEarshot + kCloseEnough) continue;
                    if (const auto why = busy(a.get()); !why.empty()) {
                        // A gossip in earshot who could have told something, but isn't free.
                        if (d <= kEarshot && !Delivery::InPlayersCompany(a.get()) &&
                            Delivery::GossipScore(a.get()) >= Settings::MinTellerScore() &&
                            !(Delivery::NeverOf(a.get()) & Never::kTell) && !Resting(a->GetFormID())) {
                            NotFree(NameOf(a.get()) + " (" + why + ")");
                        }
                        if (why != "asleep" && !Delivery::InIntimateScene(a.get())) occupied.emplace_back(a.get(), pos);
                        continue;
                    }
                    nearby.push_back({ a.get(), pos, d, Delivery::InPlayersCompany(a.get()), Delivery::NeverOf(a.get()) });
                }
            }
            if (nearby.empty()) {
                Why("nobody free to talk near the player");
                return;
            }
            // Nobody starts over someone still speaking: the player, anyone who could hear the telling,
            // or whoever might be told it. (The worker's starter.speaking_seconds cover a line SkyrimNet
            // logged; this covers one it hasn't, or one longer than that, such as a bard's song.) At 0
            // the player has turned waiting for a line off, and this with it. The tally names who.
            if (Settings::StarterSpeakingSeconds() > 0.0) {
                const float hearing = kEarshot + kCloseEnough;
                std::string talker = IsTalking(player) ? std::string("the player") : std::string();
                if (talker.empty()) {
                    if (auto* lists = RE::ProcessLists::GetSingleton()) {
                        for (auto& handle : lists->highActorHandles) {
                            auto a = handle.get();
                            if (!a || a->IsDead() || !a->Is3DLoaded()) continue;
                            if (interior ? a->GetParentCell() != playerCell : a->GetWorldspace() != playerWorld) continue;
                            if (a->GetPosition().GetDistance(playerPos) > hearing) continue;
                            if (IsTalking(a.get())) {
                                talker = NameOf(a.get());
                                if (talker.empty()) talker = fmt::format("{:08X}", a->GetFormID());
                                break;
                            }
                        }
                    }
                }
                if (!talker.empty()) {
                    Why("someone near the player is speaking (IsTalking: " + talker + ")");
                    return;
                }
            }
            std::sort(nearby.begin(), nearby.end(), [](const Near& x, const Near& y) { return x.toPlayer < y.toPlayer; });

            const double now = Rumours::Now();
            // Everyone who could overhear a telling, busy or not: a person it's about may be among them.
            std::vector<std::pair<RE::Actor*, RE::NiPoint3>> around;
            if (auto* lists = RE::ProcessLists::GetSingleton()) {
                for (auto& handle : lists->highActorHandles) {
                    auto a = handle.get();
                    if (!a || a->IsDead() || a->IsDisabled() || !a->Is3DLoaded()) continue;
                    if (interior ? a->GetParentCell() != playerCell : a->GetWorldspace() != playerWorld) continue;
                    const auto pos = a->GetPosition();
                    if (pos.GetDistance(playerPos) <= kEarshot * 2.0f) around.emplace_back(a.get(), pos);
                }
            }
            const auto hour = static_cast<std::int64_t>(std::floor(now * 24.0));

            int inEarshot = 0, notGossips = 0, neverTell = 0, resting = 0, nothingToTell = 0, alreadyTold = 0, noListener = 0, heldBack = 0, onlySubjects = 0;
            std::vector<const Near*> quiet;  // the gossips in earshot: old talk's tellers, if it comes to that
            for (const auto& g : nearby) {
                if (g.toPlayer > kEarshot) break;  // sorted: nobody further is in earshot
                if (g.party) continue;             // the party is in no mill
                ++inEarshot;
                if (g.never & Never::kTell) {
                    ++neverTell;
                    continue;
                }
                // Told something lately: others get a turn, and they start no old talk meanwhile either.
                if (Resting(g.actor->GetFormID())) {
                    ++resting;
                    continue;
                }
                const double tellerGossip = Delivery::GossipScore(g.actor);
                const auto picks = Delivery::PickTellings(g.actor, now);
                if (tellerGossip >= Settings::MinTellerScore()) quiet.push_back(&g);
                if (picks.empty()) {
                    ++(tellerGossip >= Settings::MinTellerScore() ? nothingToTell : notGossips);
                    continue;
                }
                // Their first item may not be tellable here (told already, or nobody close it may go
                // to): then the next. Only the first is marked in their bio, so whichever it is is named in
                // the narration.
                int* outcome = nullptr;  // why this gossip told nothing: the last candidate's reason, counted once
                for (std::size_t pi = 0; pi < picks.size(); ++pi) {
                    const Rumours::Heard* pick = &picks[pi];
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

                    // Whom to tell: someone who hasn't heard it, else anyone the teller doesn't know has; the
                    // nearest of those. What
                    // the teller was there for isn't told to anyone it names, who was in it with them. With
                    // anyone else who was there ("we fought our way through...") it's talked over, as no news
                    // to either: once, and only when there's nobody to whom it would be.
                    enum Rank { kNews, kShared, kHeardIt };
                    RE::Actor* listener = nullptr;
                    int        listenerRank = kHeardIt;
                    float      best = kCloseEnough;
                    // Close enough, but passed over: why, for the log.
                    enum class Passed { BelowAskScore, HeardIt, WasThere };
                    std::vector<std::pair<RE::Actor*, Passed>> passedOver;
                    bool hadIt = false;  // someone close has heard it told already, and this gossip knows
                    auto consider = [&](RE::Actor* l, const RE::NiPoint3& pos) {
                        if (std::fabs(pos.z - g.pos.z) > kSameFloor) return;
                        const float d = pos.GetDistance(g.pos);
                        if (d > kCloseEnough) return;
                        if (pick->firstHand && named(l)) return;
                        // Someone it is about isn't told it, but a big enough gossip may ask them whether
                        // it's true: once, as only someone who hasn't heard it yet is asked. Talk about the
                        // player is told to the player as ever.
                        if (!pick->firstHand && l != player && named(l)) {
                            const bool heard = Rumours::CertainlyHeard(pick->id, l->GetFormID());
                            if (tellerGossip < Settings::AskSubjectScore() || heard) {
                                passedOver.emplace_back(l, heard ? Passed::HeardIt : Passed::BelowAskScore);
                                return;
                            }
                        } else if (l != player && Rumours::KnowsFirstHand(pick->id, l->GetFormID())) {
                            // Whose story it is, or someone who was there, even where this telling no longer
                            // names them ("some outlander woman"): not told their own story back as talk, nor
                            // what they saw with the teller.
                            passedOver.emplace_back(l, Passed::WasThere);
                            return;
                        }
                        const bool there = pick->firstHand && Rumours::WasThere(pick->id, l->GetFormID());
                        if (there && Rumours::CertainlyHeard(pick->id, l->GetFormID())) {
                            passedOver.emplace_back(l, Passed::WasThere);
                            return;
                        }
                        // A room is told once, not once per person in it: all who were at a telling know the
                        // others have heard it, whoever told it. Someone who missed it doesn't, and may tell
                        // them: in their own words, and with other people around to answer.
                        if (Rumours::HeardTogether(pick->id, g.actor->GetFormID(), l->GetFormID())) {
                            hadIt = true;
                            return;
                        }
                        const int rank = there ? kShared : Rumours::HasHeard(pick->id, l->GetFormID()) ? kHeardIt : kNews;
                        if (listener && (rank > listenerRank || (rank == listenerRank && d >= best))) return;
                        listener = l;
                        listenerRank = rank;
                        best = d;
                    };
                    for (const auto& l : nearby) {
                        if (l.actor == g.actor || (l.party && !mayTellParty) || l.never & Never::kKnow) continue;
                        consider(l.actor, l.pos);
                    }
                    if (mayTellPlayer) consider(player, playerPos);
                    // Someone it's about, passed over: said in the log, as success here is an absence.
                    for (const auto& [n, why] : passedOver) {
                        bool first;
                        {
                            std::lock_guard lk(g_lock);
                            if (g_passedLogged.size() > 2000) g_passedLogged.clear();
                            first = g_passedLogged.insert({ g.actor->GetFormID(), pick->id, n->GetFormID(), hour }).second;
                        }
                        if (!first) continue;
                        logger::info("Gossip: {} ({:08X}, gossip {:.2f}) doesn't tell rumour #{} to {} ({:08X}): {}; {}",
                                     NameOf(g.actor), g.actor->GetFormID(), tellerGossip, pick->id, NameOf(n), n->GetFormID(),
                                     why == Passed::WasThere  ? std::string("they were there, and know it better than the talk")
                                     : why == Passed::HeardIt ? std::string("it's about them, and they've heard it already")
                                                              : fmt::format("it's about them, and only a gossip of {:.2f} or more would ask them", Settings::AskSubjectScore()),
                                     listener ? fmt::format("tells {} instead", NameOf(listener))
                                     : hadIt  ? std::string("and the others close by have had it already")
                                              : std::string("nobody else is close"));
                    }
                    if (!listener) {
                        outcome = !passedOver.empty() ? &onlySubjects : hadIt ? &alreadyTold : &noListener;
                        continue;
                    }

                    // Talk about someone who could overhear it: the more careful the teller, and the
                    // closer that person, the likelier the teller waits. Never for talk about the player,
                    // nor what the teller was there for, nor someone the teller is asking about it.
                    if (!pick->firstHand) {
                        const double caution = Caution(tellerGossip);
                        RE::Actor*   heldFor = nullptr;
                        float        heldAt = 0.0f;
                        double       heldChance = 0.0;
                        for (const auto& [n, pos] : around) {
                            if (caution <= 0.0) break;
                            if (n == g.actor || n == listener || !named(n)) continue;
                            if (std::fabs(pos.z - g.pos.z) > kSameFloor) continue;
                            const float d = pos.GetDistance(g.pos);
                            if (d > kEarshot) continue;
                            const double chance = caution * (1.0 - static_cast<double>(d) / kEarshot);
                            if (HoldRoll(g.actor->GetFormID(), pick->id, n->GetFormID(), hour) < chance) {
                                heldFor = n;
                                heldAt = d;
                                heldChance = chance;
                                break;
                            }
                        }
                        if (heldFor) {
                            bool first;
                            {
                                std::lock_guard lk(g_lock);
                                if (g_heldLogged.size() > 2000) g_heldLogged.clear();
                                first = g_heldLogged.insert({ g.actor->GetFormID(), pick->id, heldFor->GetFormID(), hour }).second;
                            }
                            if (first) {
                                logger::info("Gossip: {} ({:08X}, gossip {:.2f}) holds back rumour #{}: {} ({:08X}), whom it's about, is "
                                             "{:.0f}u away and could overhear (a {:.0f}% chance of waiting, this hour)",
                                             NameOf(g.actor), g.actor->GetFormID(), tellerGossip, pick->id, NameOf(heldFor),
                                             heldFor->GetFormID(), heldAt, heldChance * 100.0);
                            }
                            outcome = &heldBack;
                            continue;
                        }
                    }

                    const std::string gn = NameOf(g.actor);
                    const std::string ln = NameOf(listener);
                    if (gn.empty() || ln.empty()) {
                        outcome = &noListener;
                        continue;
                    }

                    // Asked, not told, when the listener is someone this version still names. What the
                    // teller was there for is told as theirs. All say which story: with only the mark in
                    // their bio to go by, they'd now and then tell another of their memories, or another of
                    // the rumours beside it.
                    const bool        ask = !pick->firstHand && named(listener);
                    const bool        shared = pick->firstHand && listenerRank == kShared;
                    const std::string story = (pick->own              ? ", as " + gn + " remembers it: "
                                               : pick->teller.empty() ? std::string(": ")
                                                                      : ", here in " + pick->teller + "'s words: ") + pick->text;
                    const std::string place = Delivery::PlaceOf(pick->mill);
                    const std::string narration =
                        shared ? gn + " turns to " + ln + " to talk over something they were both there for, no news to either of them" + story
                        : pick->firstHand ? gn + " turns to " + ln + " to tell them about something " + gn + " was there for" + story
                        : ask ? gn + " turns to " + ln + " to ask whether it's true, what people in " + place + " are saying about " +
                                    (listener == player ? std::string("them") : ln) + ": " + pick->text
                              : gn + " turns to " + ln + " to pass on some of the talk going round " + place + ": " + pick->text;

                    // Party members who may not be told are left out of the audience too, so
                    // SkyrimNet doesn't pick them to answer what they overheard.
                    std::vector<RE::FormID> audience;
                    std::vector<RE::FormID> earshot{ player->GetFormID() };
                    std::vector<RE::FormID> carriers;  // who may take it home: in earshot, not travelling with us, and someone who tells
                    const bool              restrict = !mayTellParty && std::any_of(nearby.begin(), nearby.end(), [](auto& n) { return n.party; });
                    for (const auto& n : nearby) {
                        if (n.pos.GetDistance(g.pos) > kEarshot) continue;
                        if (n.party && !mayTellParty) continue;
                        earshot.push_back(n.actor->GetFormID());
                        if (!n.party && n.actor != g.actor && !(n.never & Never::kTell)) carriers.push_back(n.actor->GetFormID());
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
                        NoteStarted(g.actor->GetFormID());
                        // Who heard it said, which is more than the narration's audience: the busy, and party
                        // members who may not be told, who stand there all the same.
                        auto heard = earshot;
                        for (const auto& n : nearby) {
                            if (n.party && !mayTellParty && n.pos.GetDistance(g.pos) <= kEarshot) heard.push_back(n.actor->GetFormID());
                        }
                        for (const auto& [n, pos] : occupied) {
                            if (pos.GetDistance(g.pos) <= kEarshot) heard.push_back(n->GetFormID());
                        }
                        Rumours::NoteAiring(pick->id, pick->mill, g.actor->GetFormID(), listener->GetFormID(), heard, now);
                        logger::info("Gossip: {} ({:08X}) {} rumour #{} {} {} ({:08X}), {:.0f}u from the player{}{}: {}", gn,
                                     g.actor->GetFormID(),
                                     ask              ? "asks about"
                                     : shared         ? "talks over, as both were there,"
                                     : pick->own      ? "tells, in their own words,"
                                     : pick->firstHand ? "tells, as someone who was there,"
                                                      : "passes on",
                                     pick->id, ask || shared ? "with" : "to", ln,
                                     listener->GetFormID(), g.toPlayer, restrict ? ", party left out" : "",
                                     last.seconds < 0.0 ? std::string()
                                                        : fmt::format(", {:.0f} s after the last line ({})", last.seconds,
                                                                      last.party ? "the party's chatter" : "anyone else's"),
                                     pick->text);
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
            // Old talk: once nobody free in the room has anything left they'd tell (they've told it, it's
            // talked to death, it's about them, or they'd keep it), now and then a gossip talks over old
            // news everyone knows: a rumour kept as world knowledge, which they heard. Someone busy (a
            // bard mid-song, someone talking with the player) doesn't hold the room back.
            // starter.old_talk_chance is a minute's; the room is only looked over when it comes up.
            std::string oldWhy;
            auto        stillToTell = [&]() -> std::string {
                const float roomReach = kEarshot * 2.0f;
                auto*       lists = RE::ProcessLists::GetSingleton();
                if (!lists) return {};
                for (auto& handle : lists->highActorHandles) {
                    auto a = handle.get();
                    if (!a || !present(a.get()) || Delivery::InPlayersCompany(a.get())) continue;
                    const auto pos = a->GetPosition();
                    // The same floor: someone upstairs is in another room, and can't start a telling here.
                    if (std::fabs(pos.z - playerPos.z) > kSameFloor) continue;
                    if (!interior && pos.GetDistance(playerPos) > roomReach) continue;
                    if (!busy(a.get()).empty() || Delivery::GossipScore(a.get()) < Settings::MinTellerScore()) continue;
                    const RE::FormID who = a->GetFormID();
                    const auto       left = Delivery::LeftToTell(a.get(), now, [&](std::int32_t id) {
                        if (Rumours::WasAtTelling(id, who)) return true;
                        std::lock_guard lk(g_lock);
                        return g_told.contains({ who, id });
                    });
                    if (left) {
                        const auto n = NameOf(a.get());
                        return fmt::format("{} still has rumour #{} to tell ({:.0f}u from the player)", n.empty() ? fmt::format("{:08X}", who) : n,
                                           left, pos.GetDistance(playerPos));
                    }
                }
                return {};
            };
            if (!quiet.empty() && Settings::OldTalkChance() > 0.0) {
                const double perCheck = 1.0 - std::pow(1.0 - std::min(Settings::OldTalkChance(), 0.999), kPollMs / 60000.0);
                if (Roll() < perCheck) {
                    if (const auto holder = stillToTell(); !holder.empty()) {
                        OldCame(holder);
                        oldWhy = "; old talk came up, but " + holder;
                    } else {
                        const double coolDays = Settings::OldTalkHours() / 24.0;
                        int          noOld = 0, lately = 0, nobody = 0;
                        for (const Near* g : quiet) {
                            const auto*      tb = g->actor->GetActorBase();
                            const RE::FormID self = g->actor->GetFormID(), selfBase = tb ? tb->GetFormID() : 0;
                            auto             about = [](const Rumours::Old& o, RE::Actor* a) {
                                const auto* b = a->GetActorBase();
                                return std::any_of(o.subjects.begin(), o.subjects.end(), [&](RE::FormID f) {
                                    return f == a->GetFormID() || (b && f == b->GetFormID());
                                });
                            };
                            const auto mills = set->MillsFor(g->actor);
                            const auto olds = Rumours::OldNews(self);
                            if (olds.empty()) {
                                ++noOld;
                                continue;
                            }
                            // Not about themselves, and not what their people talked over lately.
                            std::vector<const Rumours::Old*> fit;
                            {
                                std::lock_guard lk(g_lock);
                                for (const auto& o : olds) {
                                    if (std::find(o.subjects.begin(), o.subjects.end(), self) != o.subjects.end() ||
                                        (selfBase && std::find(o.subjects.begin(), o.subjects.end(), selfBase) != o.subjects.end())) {
                                        continue;
                                    }
                                    const bool recent = std::any_of(mills.begin(), mills.end(), [&](const std::string& m) {
                                        auto it = g_oldAired.find({ o.id, m });
                                        return it != g_oldAired.end() && now - it->second < coolDays;
                                    });
                                    if (!recent) fit.push_back(&o);
                                }
                            }
                            if (fit.empty()) {
                                ++lately;
                                continue;
                            }
                            const auto* o = fit[std::min(fit.size() - 1, static_cast<std::size_t>(Roll() * fit.size()))];
                            // Whom with: whoever is closest, but not someone it's about (the player excepted).
                            RE::Actor* listener = nullptr;
                            float      best = kCloseEnough;
                            auto       consider = [&](RE::Actor* l, const RE::NiPoint3& pos) {
                                if (std::fabs(pos.z - g->pos.z) > kSameFloor) return;
                                const float d = pos.GetDistance(g->pos);
                                if (d > best || (l != player && about(*o, l))) return;
                                listener = l;
                                best = d;
                            };
                            for (const auto& l : nearby) {
                                if (l.actor == g->actor || (l.party && !mayTellParty) || l.never & Never::kKnow) continue;
                                consider(l.actor, l.pos);
                            }
                            if (mayTellPlayer) consider(player, playerPos);
                            const std::string gn = NameOf(g->actor);
                            const std::string ln = listener ? NameOf(listener) : std::string();
                            if (!listener || gn.empty() || ln.empty()) {
                                ++nobody;
                                continue;
                            }
                            const std::string narration = gn + " turns to " + ln +
                                                          " to talk over some old news, something everyone already knows and still brings up now "
                                                          "and then, not news to either of them. " +
                                                          o->text;
                            std::vector<RE::FormID> audience;
                            std::vector<RE::FormID> earshot{ player->GetFormID() };
                            const bool restrict = !mayTellParty && std::any_of(nearby.begin(), nearby.end(), [](auto& n) { return n.party; });
                            for (const auto& n : nearby) {
                                if (n.pos.GetDistance(g->pos) > kEarshot || (n.party && !mayTellParty)) continue;
                                earshot.push_back(n.actor->GetFormID());
                            }
                            if (restrict) audience = earshot;
                            const int id = SkyrimNet::RegisterEvent("direct_narration", narration, self, listener->GetFormID(), audience);
                            CoolDown(Settings::StarterCooldownSeconds());
                            OldCame("");
                            if (id != 0) {
                                Told();
                                NoteStarted(self);
                                {
                                    std::lock_guard lk(g_lock);
                                    for (const auto& m : mills) g_oldAired[{ o->id, m }] = now;
                                }
                                logger::info("Gossip: {} ({:08X}) talks over old news, rumour #{}, with {} ({:08X}), {:.0f}u from the player; "
                                             "nobody free nearby has anything left to tell: {}",
                                             gn, self, o->id, ln, listener->GetFormID(), g->toPlayer, o->text);
                            } else {
                                Why("SkyrimNet refused the telling");
                                logger::warn("Gossip: SkyrimNet stored nothing for '{}' -- event type disabled or filtered?", narration);
                            }
                            return;
                        }
                        oldWhy = fmt::format("; old talk came up, but {} had heard no old news, {} only old news their people talked over lately, "
                                             "{} nobody close",
                                             noOld, lately, nobody);
                        OldCame(noOld ? "the gossips had heard no old news" : lately ? "only old news talked over lately" : "nobody close");
                    }
                }
            }
            if (inEarshot == 0) {
                Why("nobody outside the party within earshot of the player");
            } else {
                Why("gossips in earshot, but none could tell",
                    fmt::format("{} within earshot: {} not gossips (below {:.2f}), {} gossips with nothing fresh to tell, "
                                "{} with nobody close who hasn't had it already, {} had nobody close to tell, {} had only people it's about or who were there close by, "
                                "{} held back (someone it's about could overhear){}{}{}",
                                inEarshot, notGossips, Settings::MinTellerScore(), nothingToTell, alreadyTold, noListener, onlySubjects,
                                heldBack,
                                resting ? fmt::format(", {} started a telling in the last {} minutes", resting, Settings::TellerCooldownMinutes())
                                        : std::string(),
                                neverTell ? fmt::format(", {} never tell (gossips.ini)", neverTell) : std::string(), oldWhy));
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
                    Never::Pump();
                    Promote::Pump();
                    Quests::Pump();
                    OldNews::Pump();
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

    bool Resting(RE::FormID ref) {
        const auto wait = std::chrono::minutes(Settings::TellerCooldownMinutes());
        if (wait.count() <= 0) return false;
        std::lock_guard lk(g_lock);
        auto            it = g_lastStarted.find(ref);
        return it != g_lastStarted.end() && Clock::now() - it->second < wait;
    }

    void Reset() {
        {
            std::lock_guard lk(g_lock);
            g_told.clear();
            g_lastStarted.clear();
            g_heldLogged.clear();
            g_passedLogged.clear();
            g_oldAired.clear();
        }
        CoolDown(kSettleSeconds);
    }
}
