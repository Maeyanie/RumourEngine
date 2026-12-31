#pragma once

// What someone has changed, for the log, so a report of odd talk needn't start with questions. Changed lines of
// wording.ini are logged as they're read (Wording.h), and settings that aren't at their defaults as they're
// refreshed (Settings.h).

namespace RumourEngine::Report {

    /** Hold every copy of our prompts SkyrimNet could use against the shipped ones, and log those that differ in
     *  full, with what was changed marked. Again at a load only if that has changed since. */
    void Prompts();
}
