#pragma once

#include <span>
#include <string_view>

// The prompts and wording.ini as they shipped with this DLL, put into it by cmake/EmbedShipped.cmake.

namespace RumourEngine::Shipped {

    struct File {
        std::string_view path;  // under prompts/, with forward slashes
        std::string_view text;  // UTF-8, lines ending in \n
    };

    std::span<const File> Prompts();
    std::string_view      Wording();
}
