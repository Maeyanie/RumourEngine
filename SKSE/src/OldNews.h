#pragma once

// oldnews.ini and its patches (ADR-001, "Old news from files"): what people already knew when the
// game began, written by hand. Each section is one piece of old news:
//
//   [markarth_incident]
//   where = Skyrim                 ; or holds and towns, comma-separated: The Reach, Windhelm
//   text  = From 4E 174 to 176 the Forsworn held the Reach ...
//   plugin = Dawnguard.esm         ; optional: only while this plugin is loaded
//   notability = 0.8               ; optional
//
// Each becomes a rumour every mill it names has had for a month, stale already, kept as world
// knowledge for them and in their old talk, like a quest's old news. A changed entry is told
// again; one taken out of the files (or whose plugin is gone) is taken back.

namespace RumourEngine::OldNews {

    /** A save is loaded or closed: the files are read again once it's ready. */
    void Reset();

    /** The worker, every poll: once a load, when the session is ready, bring the save's old news
     *  in line with the files. */
    void Pump();
}
