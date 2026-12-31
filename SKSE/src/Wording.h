#pragma once

#include <initializer_list>
#include <string>
#include <string_view>
#include <utility>

// What the DLL itself says to a model: who turns to whom to tell what, the lines in a bio, the memory of
// having started a rumour. From wording.ini and any *_wording.ini, with the shipped lines for what they
// leave out or get wrong. The prompts are SkyrimNet's to load (Report.h has them for the log).

namespace RumourEngine::Wording {

    /** Read the files, and log each line that isn't as shipped. Once, before anything is said. */
    void Load();

    /** A line by "section.key", such as "tellings.pass_on", with its {names} filled in. Any thread. */
    std::string Say(std::string_view key, std::initializer_list<std::pair<std::string_view, std::string_view>> values = {});
}
