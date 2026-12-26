#pragma once

// Who takes no part in the talk (ADR-001, "Never"): gossips.ini [Never] and its
// *_gossips.ini patches, "who = start, know, tell". Who is a person's name or an NPC's
// editor ID, "faction:EditorID", or "group:Name" for one of SkyrimNet's NPC groups.
// Several lines that fit one person add up.
//
// Factions are the ones someone is in now, from the last look at them on the main
// thread, or the ones their record has until they've been seen. SkyrimNet's API can't
// say who is in a group, but its prompts can, so ours hand the groups over as they
// render (components/rumourengine/note_groups.prompt), and they're kept with the save.

namespace RumourEngine::Never {

    enum What : unsigned {
        kStart = 1 << 0,  // none of their memories become rumours
        kKnow = 1 << 1,   // no talk in their prompts, and nobody picks them to tell; so they tell none either
        kTell = 1 << 2,   // they never bring a rumour up, not even their own story
    };

    /** gossips.ini, and the groups kept from this save. Once the mills are built and the database is open. */
    void Load();

    /** A save is loaded or closed: forget everyone. */
    void Reset();

    /** There are lines at all, so it's worth asking. Any thread. */
    bool Any();

    /** There are lines for groups, and SkyrimNet can hand them over (API v18). Any thread. */
    bool WantsGroups();

    /** What someone never does, by reference (or a named person's base form) and base form: What bits.
     *  Reads nothing of the game's or SkyrimNet's. Any thread. */
    unsigned For(RE::FormID ref, RE::FormID base);

    /** Note a loaded person's name and factions as they are now. Main thread only: it reads their
     *  factions (Delivery::InPlayersCompany says why). */
    void Look(RE::Actor* actor);

    /** The groups SkyrimNet has someone in, all of them. Any thread. */
    void NoteGroups(std::uint64_t uuid, const std::vector<std::string>& groups);

    /** Keep what NoteGroups heard with the save. The worker thread. */
    void Pump();

    /** Counts changes to anyone's answer, so what is built from them knows to rebuild. Any thread. */
    std::uint64_t Version();
}
