#pragma once

#include "Mills.h"
#include "Rumours.h"

#include <functional>

// What NPCs know of the talk, in their prompts (ADR-001, "Delivery"):
//   get_rumourengine_talk(actorUUID)  the bio's "## Local talk" block
//   get_rumourengine_news(actorUUID)  the GameMaster's "Also keen to pass on" line, gossips only

namespace RumourEngine::Delivery {

    /** Register the decorators. kDataLoaded, after SkyrimNet is bound. */
    void RegisterDecorators();

    /** Following the player now: in no mill, told nothing from here. The teammate flag,
     *  CurrentFollowerFaction or a mills.ini [Party] faction says so; and someone seen following
     *  stays in the party while they're close to the player and not dismissed, as some follower
     *  mods clear the flag while the follower idles near a player who has stopped. Main thread
     *  only: it reads their factions, which the game rebuilds as a save loads, and a reader on
     *  another thread then finds pointers that aren't. Anywhere else, ask SeenFollowing. */
    bool InPlayersCompany(RE::Actor* actor);

    /** WatchParty has looked since this save was loaded, so SeenFollowing knows. False from the
     *  moment a save starts to close. Any thread. */
    bool PartyKnown();

    /** InPlayersCompany, as WatchParty last found it: a few seconds old at most. By reference. Any thread. */
    bool SeenFollowing(RE::FormID ref);

    /** SkyrimNet UUIDs of who WatchParty last found in the player's company: loaded, alive and
     *  following. Taken on the main thread, for a thread that can't ask about actors itself.
     *  Any thread. */
    std::vector<std::uint64_t> PartyUUIDs();

    /** A save is loaded or closed: forget who was seen following. */
    void ResetParty();

    /** Main thread, every few seconds: ask about everyone loaded, so a follower is seen
     *  following while the game still marks them, before their mod clears the flag; and about the
     *  followers who aren't loaded. What it finds is what the other threads go by. */
    void WatchParty();

    /** In an OStim or SexLab scene: nobody starts a telling, or is told one, mid-scene. Main
     *  thread only, as InPlayersCompany is. */
    bool InIntimateScene(RE::Actor* actor);

    /** What gossips.ini [Never] keeps them from: Never::What bits. Any thread. */
    unsigned NeverOf(RE::Actor* actor);

    /** 0 to 1: their job, their bio's reading and gossips.ini (Gossip.h). Asking about a loaded
     *  actor also has their bio read if it never was, or has changed. */
    double GossipScore(RE::Actor* actor);

    /** The same by reference and base form, which reads nothing of the game's. Any thread. */
    double GossipScore(RE::FormID ref, RE::FormID base);

    /** The same, for a mill member who needn't be loaded: the hop simulation weights shared members by it. */
    double GossipScoreOf(const Mills::Person& person);

    /** What this gossip most wants to pass on: their freshest item that isn't about them and
     *  that nobody else has just told. Empty for anyone below the teller score, or in an intimate
     *  scene, and for everyone until WatchParty has looked. The bio and the GossipStarter both ask
     *  this, so the item a telling is started for is the one their bio puts first. Any thread. */
    std::optional<Rumours::Heard> PickTelling(RE::Actor* actor, double now);
    /** The same, in order: what they'd tell first, then what next if that can't be told here. */
    std::vector<Rumours::Heard> PickTellings(RE::Actor* actor, double now, std::size_t max = 4);

    /** Something they'd still tell, by id (0 if nothing): what PickTellings would offer, less what `toldIt` says they've
     *  passed on already, and counting what only waits behind someone else's telling. Once nobody
     *  free nearby has anything left, a gossip may bring up old news (ADR-001, "Old talk"). */
    std::int32_t LeftToTell(RE::Actor* actor, double now, const std::function<bool(std::int32_t)>& toldIt);

    /** The mill's place for prompts: "Whiterun", "the East Empire Company". */
    std::string PlaceOf(const std::string& mill);

    /** The bio block and the GameMaster line, as the decorators render them: on SkyrimNet's own
     *  threads, whatever the game is doing, so they read no more of the actor than who it is. */
    std::string BuildTalk(RE::Actor* actor);
    std::string BuildNews(RE::Actor* actor);
}
