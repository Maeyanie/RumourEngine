#include "Delivery.h"
#include "Gossip.h"
#include "GossipStarter.h"
#include "Mills.h"
#include "Never.h"
#include "Placements.h"
#include "Runtime.h"
#include "Session.h"
#include "Settings.h"
#include "SkyrimNet.h"
#include "Text.h"

#include <nlohmann/json.hpp>

namespace RumourEngine::Delivery {

    namespace {

        constexpr RE::FormID kCurrentFollowerFaction = 0x0005C84E;
        constexpr RE::FormID kDismissedFollowerFaction = 0x0005C84C;

        // Someone last seen following stays in the party while this close to the player (half a
        // cell): some follower mods clear the teammate flag while the follower idles around a
        // player who has stopped (Sofia's sandbox), and they're no less in the party for it.
        constexpr float kStillWithPlayer = 2048.0f;

        /** Why someone counts as following: the game's own markers, a mills.ini [Party] faction
         *  alone, or only being close to the player after one of those. */
        enum class Why { Marked, Faction, Nearby };

        std::mutex                                       g_partyLock;
        std::unordered_map<RE::FormID, Why>              g_party;  // references seen following the player this session
        std::set<std::pair<RE::FormID, Why>>             g_noted;  // logged once a session each
        std::vector<std::uint64_t>                       g_partyUuids;  // WatchParty's last look, SkyrimNet UUIDs
        std::unordered_set<RE::FormID>                   g_inScene;     // the same look: references in an intimate scene
        bool                                             g_partyKnown = false;  // it has looked since the save loaded

        // Who is in a scene, as SkyrimNet's own speaker selectors tell it. Local FormIDs.
        constexpr std::pair<RE::FormID, std::string_view> kSceneFactions[] = {
            { 0x000D93, "OStim.esp" },    // OStimExcitementFaction
            { 0x00E50F, "SexLab.esm" },   // SexLabAnimatingFaction
        };

        /** The person record for someone: by reference, else by base. */
        const Mills::Person* PersonOf(const Mills::MillSet& set, RE::FormID ref, RE::FormID base) {
            if (auto it = set.persons.find(ref); it != set.persons.end()) return &it->second;
            auto it = base ? set.persons.find(base) : set.persons.end();
            return it != set.persons.end() ? &it->second : nullptr;
        }

        std::string NameOf(RE::Actor* actor) {
            return Text::FromGame(actor ? actor->GetDisplayFullName() : nullptr);
        }

        /** Cut a telling short for the GameMaster's list, at a word, not inside a UTF-8 character. */
        std::string Shorten(std::string s, std::size_t max) {
            if (s.size() <= max) return s;
            std::size_t cut = s.find_last_of(' ', max);
            if (cut == std::string::npos || cut < max / 2) {
                cut = max;
                while (cut > 0 && (static_cast<unsigned char>(s[cut]) & 0xC0) == 0x80) --cut;
            }
            while (cut > 0 && (s[cut - 1] == ',' || s[cut - 1] == ';' || s[cut - 1] == ' ')) --cut;
            return s.substr(0, cut) + "...";
        }

        /** With debug.log_prompts, log a decorator's output when it changes for an NPC. */
        void LogIfChanged(const char* what, RE::Actor* actor, const std::string& text) {
            if (!actor || !Settings::LogPrompts()) return;
            static std::mutex                                                     lock;
            static std::map<std::pair<std::string, RE::FormID>, std::size_t> last;
            const auto                                                            h = std::hash<std::string>{}(text);
            {
                std::lock_guard lk(lock);
                auto&           slot = last[{ what, actor->GetFormID() }];
                if (slot == h) return;
                slot = h;
            }
            logger::info("{} for {} ({:08X}):{}{}", what, NameOf(actor), actor->GetFormID(), text.empty() ? " (empty)" : "\n",
                         text);
        }

        /** An actor's ranks in the factions that say whether they follow the player; -1 for none. */
        struct FollowerRanks {
            int current = -1;    // CurrentFollowerFaction
            int dismissed = -1;  // DismissedFollowerFaction
            int party = -1;      // the highest of the mills.ini [Party] factions
        };

        /** The base's factions come first and the reference's own changes after, so theirs win:
         *  the Creation Kit puts anyone recruitable in CurrentFollowerFaction at -1, and recruiting
         *  sets it to 0+. */
        FollowerRanks RanksOf(RE::Actor* actor, const std::vector<RE::FormID>& partyFactions) {
            FollowerRanks                           r;
            std::vector<std::pair<RE::FormID, int>> party;
            actor->VisitFactions([&](RE::TESFaction* f, std::int8_t rank) {
                if (!f) return false;
                const auto id = f->GetFormID();
                if (id == kCurrentFollowerFaction) {
                    r.current = rank;
                } else if (id == kDismissedFollowerFaction) {
                    r.dismissed = rank;
                } else if (std::find(partyFactions.begin(), partyFactions.end(), id) != partyFactions.end()) {
                    auto it = std::find_if(party.begin(), party.end(), [&](const auto& p) { return p.first == id; });
                    if (it != party.end()) it->second = rank;
                    else party.emplace_back(id, rank);
                }
                return false;
            });
            for (const auto& [id, rank] : party) r.party = std::max(r.party, rank);
            return r;
        }

        /** How far from the player, in the same interior or worldspace; -1 if elsewhere, dead or disabled. */
        float DistanceToPlayer(RE::Actor* actor) {
            auto* player = RE::PlayerCharacter::GetSingleton();
            if (!player || actor->IsDead() || actor->IsDisabled()) return -1.0f;
            auto* here = player->GetParentCell();
            auto* there = actor->GetParentCell();
            if (!here || !there) return -1.0f;
            if (here->IsInteriorCell() || there->IsInteriorCell()) {
                if (here != there) return -1.0f;
            } else if (player->GetWorldspace() != actor->GetWorldspace()) {
                return -1.0f;
            }
            return player->GetPosition().GetDistance(actor->GetPosition());
        }

        /** Note why someone counts as following, the first time in a session it's for that reason. */
        void NoteWhy(RE::Actor* actor, Why why, float distance) {
            if (why == Why::Marked) return;
            {
                std::lock_guard lk(g_partyLock);
                if (!g_noted.insert({ actor->GetFormID(), why }).second) return;
            }
            if (why == Why::Faction) {
                logger::info("Party: {} ({:08X}) is following the player by a mills.ini [Party] faction", NameOf(actor), actor->GetFormID());
            } else {
                logger::info("Party: {} ({:08X}) has nothing marking them as following now, but is still in the party while close to "
                             "the player ({:.0f} units away)",
                             NameOf(actor), actor->GetFormID(), distance);
            }
        }
    }

    bool InPlayersCompany(RE::Actor* actor) {
        if (!actor || actor->IsPlayerRef()) return false;
        static const std::vector<RE::FormID> kNone;
        const auto set = Mills::Current();
        const auto ranks = RanksOf(actor, set ? set->partyFactions : kNone);
        const auto ref = actor->GetFormID();
        // What the game and the follower mods say now: the teammate flag, CurrentFollowerFaction,
        // or a follower mod's own faction from mills.ini [Party].
        if (actor->IsPlayerTeammate() || ranks.current >= 0 || ranks.party >= 0) {
            const auto why = actor->IsPlayerTeammate() || ranks.current >= 0 ? Why::Marked : Why::Faction;
            {
                std::lock_guard lk(g_partyLock);
                g_party[ref] = why;
            }
            NoteWhy(actor, why, 0.0f);
            return true;
        }
        // Seen following, this session or (as the last hourly look found) before it, and still
        // close by: idling while the player has stopped, not dismissed. Dismissed for certain
        // (the game's DismissedFollowerFaction), or gone off, ends it.
        bool seen;
        {
            std::lock_guard lk(g_partyLock);
            seen = g_party.contains(ref);
        }
        const auto* base = actor->GetActorBase();
        if (!seen && !(base && Placements::Following(base->GetFormID()))) return false;
        const float distance = DistanceToPlayer(actor);
        if (ranks.dismissed < 0 && distance >= 0.0f && distance <= kStillWithPlayer) {
            {
                std::lock_guard lk(g_partyLock);
                g_party[ref] = Why::Nearby;
            }
            NoteWhy(actor, Why::Nearby, distance);
            return true;
        }
        bool was;
        {
            std::lock_guard lk(g_partyLock);
            was = g_party.erase(ref) > 0;
        }
        if (was) {
            logger::info("Party: {} ({:08X}) has left the player's company: {}", NameOf(actor), ref,
                         ranks.dismissed >= 0 ? std::string("dismissed")
                         : distance < 0.0f    ? std::string("not where the player is")
                                              : fmt::format("{:.0f} units away, and nothing marks them as following", distance));
        }
        return false;
    }

    std::vector<std::uint64_t> PartyUUIDs() {
        std::lock_guard lk(g_partyLock);
        return g_partyUuids;
    }

    void ResetParty() {
        std::lock_guard lk(g_partyLock);
        g_party.clear();
        g_noted.clear();
        g_partyUuids.clear();
        g_inScene.clear();
        g_partyKnown = false;
    }

    bool PartyKnown() {
        std::lock_guard lk(g_partyLock);
        return g_partyKnown;
    }

    bool SeenFollowing(RE::FormID ref) {
        std::lock_guard lk(g_partyLock);
        return g_party.contains(ref);
    }

    void WatchParty() {
        if (!Session::IsReady()) return;  // the save closed while this waited its turn
        auto* lists = RE::ProcessLists::GetSingleton();
        auto* player = RE::PlayerCharacter::GetSingleton();
        if (!lists || !player || !player->Is3DLoaded()) return;
        std::vector<std::uint64_t>     uuids;
        std::unordered_set<RE::FormID> asked, inScene;
        for (auto& handle : lists->highActorHandles) {
            auto a = handle.get();
            if (!a) continue;
            if (InIntimateScene(a.get())) inScene.insert(a->GetFormID());
            if (a->IsDead()) continue;
            asked.insert(a->GetFormID());
            Never::Look(a.get());
            if (InPlayersCompany(a.get())) {
                if (const auto uuid = SkyrimNet::UUIDOf(a->GetFormID())) uuids.push_back(uuid);
            }
        }
        // Followers who aren't loaded: told to wait somewhere, or gone home since.
        std::vector<RE::FormID> away = Placements::FollowingRefs();
        {
            std::lock_guard lk(g_partyLock);
            for (const auto& [ref, why] : g_party) away.push_back(ref);
        }
        for (const auto ref : away) {
            if (!asked.insert(ref).second) continue;
            if (auto* a = RE::TESForm::LookupByID<RE::Actor>(ref)) {
                InPlayersCompany(a);
            } else {
                std::lock_guard lk(g_partyLock);
                g_party.erase(ref);
            }
        }
        std::lock_guard lk(g_partyLock);
        g_partyUuids = std::move(uuids);
        g_inScene = std::move(inScene);
        g_partyKnown = true;
    }

    /** Someone who might tell something: not following the player or in an intimate scene when
     *  WatchParty last looked. Nobody, before it has. */
    static bool FreeToTell(RE::FormID ref) {
        std::lock_guard lk(g_partyLock);
        return g_partyKnown && !g_party.contains(ref) && !g_inScene.contains(ref);
    }

    unsigned NeverOf(RE::Actor* actor) {
        if (!actor || !Never::Any()) return 0;
        const auto* base = actor->GetActorBase();
        return Never::For(actor->GetFormID(), base ? base->GetFormID() : 0);
    }

    bool InIntimateScene(RE::Actor* actor) {
        static const auto factions = [] {
            std::vector<RE::TESFaction*> found;
            for (const auto& [id, plugin] : kSceneFactions) {
                if (auto* f = Runtime::LookupForm<RE::TESFaction>(id, plugin)) found.push_back(f);
            }
            return found;
        }();
        if (!actor || factions.empty()) return false;
        bool in = false;
        actor->VisitFactions([&](RE::TESFaction* f, std::int8_t rank) {
            if (rank >= 0 && std::find(factions.begin(), factions.end(), f) != factions.end()) in = true;
            return in;
        });
        return in;
    }

    double GossipScore(RE::Actor* actor) {
        const auto* base = actor ? actor->GetActorBase() : nullptr;
        return actor ? GossipScore(actor->GetFormID(), base ? base->GetFormID() : 0) : 0.0;
    }

    double GossipScore(RE::FormID ref, RE::FormID base) {
        auto        set = Mills::Current();
        const auto* p = set ? PersonOf(*set, ref, base) : nullptr;
        if (!p) return 0.0;
        // Asked about because they matter just now, which is when their bio is worth reading.
        Gossip::Want(ref, *p);
        return Gossip::ScoreOf(*p);
    }

    double GossipScoreOf(const Mills::Person& p) { return Gossip::ScoreOf(p); }

    std::string PlaceOf(const std::string& mill) {
        auto set = Mills::Current();
        const auto* m = set ? set->Find(mill) : nullptr;
        return m ? m->placeName : mill;
    }

    std::optional<Rumours::Heard> PickTelling(RE::Actor* actor, double now) {
        auto all = PickTellings(actor, now, 1);
        if (all.empty()) return std::nullopt;
        return std::move(all.front());
    }

    std::vector<Rumours::Heard> PickTellings(RE::Actor* actor, double now, std::size_t max) {
        std::vector<Rumours::Heard> out;
        if (!actor || max == 0 || !FreeToTell(actor->GetFormID()) || NeverOf(actor) & Never::kTell) return out;
        auto set = Mills::Current();
        if (!set) return out;
        const double     gossip = GossipScore(actor);
        const auto       mills = set->MillsFor(actor);
        const auto*      base = actor->GetActorBase();
        const RE::FormID self = actor->GetFormID(), selfBase = base ? base->GetFormID() : 0;
        const int        limit = Settings::AiringsUntilStale();
        // A secret is only passed on by someone who gossips more readily than it is kept, and nor is
        // anything a close mill heard.
        auto kept = [&](const Rumours::Heard& h) {
            const double keep = std::max(h.secrecy, set->SecrecyOf(h.mill));
            return keep > 0.0 && gossip <= keep;
        };
        // What they were there for comes first, gossip or not: it happened to them, or in front of
        // them. Their own story may well be about themselves. A story someone else has just told
        // waits its turn, and one told often enough in the player's hearing is still known but no
        // longer pressed on anyone.
        // The whole of what they know, filtered, then capped: asked for only the freshest few, a gossip
        // whose freshest eight had all been told to death had nothing to tell, with older talk still
        // fresh and untold behind them (seen at the Bannered Mare, 2026-12-06).
        constexpr std::size_t kLook = 32;
        for (auto& h : Rumours::FirstHand(mills, self, selfBase, now, kLook)) {
            if (Rumours::AiredByOtherRecently(h.id, self) || kept(h) || (limit > 0 && h.airings >= limit)) continue;
            // A witness it is about leaves the telling to the one whose story it is. Some would talk,
            // but which can't be told, and someone who talks when they shouldn't is the more jarring.
            if (h.aboutThem && !h.own) continue;
            out.push_back(std::move(h));
            if (out.size() >= max) return out;
        }
        if (gossip < Settings::MinTellerScore()) return out;
        for (auto& h : Rumours::InMills(mills, self, selfBase, now, kLook)) {
            // Nobody gossips about themselves.
            if (h.aboutThem || Rumours::AiredByOtherRecently(h.id, self) || kept(h) || (limit > 0 && h.airings >= limit)) continue;
            if (std::any_of(out.begin(), out.end(), [&](const Rumours::Heard& o) { return o.id == h.id; })) continue;
            out.push_back(std::move(h));
            if (out.size() >= max) return out;
        }
        return out;
    }

    std::int32_t LeftToTell(RE::Actor* actor, double now, const std::function<bool(std::int32_t)>& toldIt) {
        if (!actor || !FreeToTell(actor->GetFormID()) || NeverOf(actor) & Never::kTell) return 0;
        auto set = Mills::Current();
        if (!set) return 0;
        const double     gossip = GossipScore(actor);
        const auto       mills = set->MillsFor(actor);
        const auto*      base = actor->GetActorBase();
        const RE::FormID self = actor->GetFormID(), selfBase = base ? base->GetFormID() : 0;
        const int        limit = Settings::AiringsUntilStale();
        // As PickTellings, but someone else's telling just now only makes it wait.
        auto kept = [&](const Rumours::Heard& h) {
            const double keep = std::max(h.secrecy, set->SecrecyOf(h.mill));
            return keep > 0.0 && gossip <= keep;
        };
        auto spent = [&](const Rumours::Heard& h) { return kept(h) || (limit > 0 && h.airings >= limit) || toldIt(h.id); };
        for (const auto& h : Rumours::FirstHand(mills, self, selfBase, now, 32)) {
            if (!spent(h) && !(h.aboutThem && !h.own)) return h.id;
        }
        if (gossip < Settings::MinTellerScore()) return 0;
        for (const auto& h : Rumours::InMills(mills, self, selfBase, now, 32)) {
            if (!spent(h) && !h.aboutThem) return h.id;
        }
        return 0;
    }

    /** The bio's line for what they'd tell next. Every turn sees it, so it says when: "given the
     *  chance" was taken as any turn, the middle of someone else's subject included. */
    static std::string KeenLine(const std::string& name, RE::FormID self, const Rumours::Heard& h) {
        const std::string keen = "Most on " + name + "'s mind just now, and worth ";
        const std::string when = " when the conversation reaches a natural pause, not in the middle of another subject";
        // The player may well be who they're talking to, and would be told their own fight as news, or what
        // the two of them have heard told already.
        std::string too;
        if (h.playerThere || Rumours::HeardTogetherBefore(h.id, self, RE::PlayerCharacter::GetSingleton()->GetFormID())) {
            if (const auto player = NameOf(RE::PlayerCharacter::GetSingleton()); !player.empty()) {
                too = " (" + player + (h.playerThere ? " was there too" : " has heard it already") + ", so it's no news to them)";
            }
        }
        if (h.own) return keen + "telling" + when + ", as " + name + " remembers it" + too + ": " + h.text;
        if (h.firstHand) {
            return keen + "telling" + when + ", since " + name + " was there and saw it" + too +
                   (h.teller.empty() ? ": " : ", here in " + h.teller + "'s words: ") + h.text;
        }
        return keen + "bringing up" + when + too + ": " + h.text;
    }

    std::string BuildTalk(RE::Actor* actor) {
        if (!actor || !PartyKnown() || SeenFollowing(actor->GetFormID())) return "";
        const unsigned never = NeverOf(actor);
        if (never & Never::kKnow) return "";
        auto set = Mills::Current();
        if (!set) return "";
        const auto mills = set->MillsFor(actor);
        if (mills.empty()) return "";
        const std::string name = NameOf(actor);
        if (name.empty()) return "";

        const double      now = Rumours::Now();
        const auto*       base = actor->GetActorBase();
        const std::size_t cap = static_cast<std::size_t>(std::max(1, Settings::MaxRumoursPerPrompt()));
        // What a client marked as fact is what they know, not talk: its own list, with its own cap.
        std::vector<Rumours::Heard> facts, talk;
        for (auto& h : Rumours::InMills(mills, actor->GetFormID(), base ? base->GetFormID() : 0, now, cap * 2)) {
            auto& list = h.fact ? facts : talk;
            if (list.size() < cap) list.push_back(std::move(h));
        }

        // The GameMaster can start a conversation without a topic, so the reason a
        // gossip was picked has to be in their own bio, or it never gets said. It is
        // marked where it is listed, and only spelled out on its own when it isn't:
        // always, for what they were there for, which isn't talk to them.
        const auto pick = PickTelling(actor, now);
        if (facts.empty() && talk.empty() && !pick) return "";
        bool listed = false;
        auto line = [&](const Rumours::Heard& h) {
            if (pick && h.id == pick->id && !pick->firstHand) {
                listed = true;
                return "- " + KeenLine(name, actor->GetFormID(), h) + "\n";
            }
            return h.aboutThem ? "- People are saying this about " + name + ": " + h.text + "\n" : "- " + h.text + "\n";
        };

        std::string md;
        std::vector<std::string> factMills;  // a heading each, in the order found
        for (const auto& h : facts) {
            if (std::find(factMills.begin(), factMills.end(), h.mill) == factMills.end()) factMills.push_back(h.mill);
        }
        for (const auto& m : factMills) {
            const auto* mill = set->Find(m);
            md += mill && mill->kind == Mills::Kind::Institution ? "## What " + name + " knows as one of " + PlaceOf(m) + "\n"
                                                                 : "## What " + name + " knows for certain\n";
            md += "Their own people's account, which " + name + " takes as true.\n";
            for (const auto& h : facts) {
                if (h.mill == m) md += line(h);
            }
            md += "\n";
        }
        if (!talk.empty()) {
            md += "## Local talk\n";
            md += "What " + name + " has heard going round " + PlaceOf(mills.front()) +
                  " lately. It is talk, not certainty: any of it may be wrong, garbled or exaggerated, and " + name +
                  " knows that.\n";
            if (never & Never::kTell) md += name + " doesn't pass talk on, and never brings any of it up.\n";
            for (const auto& h : talk) md += line(h);
        }
        if (pick && !listed) md += (md.empty() ? "" : "\n") + KeenLine(name, actor->GetFormID(), *pick) + "\n";
        return md;
    }

    std::string BuildNews(RE::Actor* actor) {
        // Someone who has just told something isn't put forward to start again. Their bio still marks
        // what's on their mind: it is what they're telling right now.
        if (actor && GossipStarter::Resting(actor->GetFormID())) return "";
        auto pick = PickTelling(actor, Rumours::Now());
        if (!pick) return "";
        // A pointer, not the story: the whole of it is in their bio.
        // The GameMaster and the speaker selector read it: only once nobody's mid-conversation.
        if (pick->firstHand) {
            return "Also keen to tell about something they were there for, once nobody's in the middle of a conversation" +
                   (pick->teller.empty() ? ": " : ", here in " + pick->teller + "'s words: ") + Shorten(pick->text, 110);
        }
        return "Also keen to pass on the talk in " + PlaceOf(pick->mill) + ", once nobody's in the middle of a conversation: " +
               Shorten(pick->text, 110);
    }

    void RegisterDecorators() {
        auto wrap = [](const char* what, std::string (*build)(RE::Actor*)) {
            return [what, build](RE::Actor* actor) -> std::string {
                // No save open, or one loading: there's nothing to say, and the actor isn't safe to read.
                if (!PartyKnown()) return "";
                try {
                    auto out = build(actor);
                    LogIfChanged(what, actor, out);
                    return out;
                } catch (const std::exception& e) {
                    logger::error("{}: {}", what, e.what());
                    return "";
                }
            };
        };
        const bool talk = SkyrimNet::RegisterDecorator(
            "get_rumourengine_talk", "RumourEngine: the talk going round this NPC's mills, for their bio",
            wrap("get_rumourengine_talk", BuildTalk));
        const bool news = SkyrimNet::RegisterDecorator(
            "get_rumourengine_news", "RumourEngine: what this gossip is keen to pass on, for the GameMaster",
            wrap("get_rumourengine_news", BuildNews));
        // For world-knowledge conditions, so a promoted rumour is known to those it reached:
        // contains(get_rumourengine_heard(actorUUID), "|57|").
        const bool heard = SkyrimNet::RegisterDecorator(
            "get_rumourengine_heard", "RumourEngine: the promoted rumours this NPC has heard, as |id|id|, for world-knowledge conditions",
            [](RE::Actor* actor) -> std::string {
                try {
                    if (!actor || NeverOf(actor) & Never::kKnow) return "";
                    return Rumours::HeardPromoted(actor->GetFormID());
                } catch (const std::exception& e) {
                    logger::error("get_rumourengine_heard: {}", e.what());
                    return "";
                }
            });
        // For gossips.ini [Never]'s group lines. The first says whether there are any, and only then do
        // our prompts open the one that calls the second, which older SkyrimNet doesn't have.
        const bool wants = SkyrimNet::RegisterDecorator(
            "get_rumourengine_wants_groups", "RumourEngine: 1 when gossips.ini has lines for NPC groups, else nothing",
            [](RE::Actor*) -> std::string { return Never::WantsGroups() ? "1" : ""; });
        const bool groups = SkyrimNet::RegisterArgsDecorator(
            "rumourengine_note_groups", "RumourEngine: takes note of the NPC groups someone is in (their UUID, get_npc_groups). Says nothing.",
            [](const std::string& args) -> std::string {
                try {
                    const auto j = nlohmann::json::parse(args, nullptr, false);
                    if (!j.is_array() || j.size() != 2 || !j[0].is_number_integer() || !j[1].is_array()) return "";
                    std::vector<std::string> names;
                    for (const auto& n : j[1]) {
                        if (n.is_string()) names.push_back(n.get<std::string>());
                    }
                    Never::NoteGroups(j[0].get<std::uint64_t>(), names);
                } catch (const std::exception& e) {
                    logger::error("rumourengine_note_groups: {}", e.what());
                }
                return "";
            });
        logger::info("Decorators: get_rumourengine_talk {}, get_rumourengine_news {}, get_rumourengine_heard {}, get_rumourengine_wants_groups {}, "
                     "rumourengine_note_groups {}",
                     talk ? "registered" : "FAILED", news ? "registered" : "FAILED", heard ? "registered" : "FAILED",
                     wants ? "registered" : "FAILED", groups ? "registered" : "needs SkyrimNet 1.4.2");
    }
}
