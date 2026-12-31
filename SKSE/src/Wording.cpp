#include "Wording.h"
#include "Ini.h"
#include "Shipped.h"

#include <map>
#include <set>

namespace RumourEngine::Wording {

    namespace {
        constexpr const char* kSections[] = { "tellings", "bio", "memories" };

        std::map<std::string, std::string, std::less<>> g_lines;  // by section.key; not changed after Load

        /** The {names} in a line. */
        std::set<std::string> Names(std::string_view line) {
            std::set<std::string> out;
            for (std::size_t at = 0; (at = line.find('{', at)) != std::string_view::npos;) {
                const auto end = line.find('}', at);
                if (end == std::string_view::npos) break;
                out.emplace(line.substr(at + 1, end - at - 1));
                at = end + 1;
            }
            return out;
        }

        /** Why a line can't stand in for the shipped one, or empty. */
        std::string Problem(const std::string& line, const std::string& shipped) {
            const auto has = Names(line), known = Names(shipped);
            for (const auto& n : has) {
                if (known.contains(n)) continue;
                std::string all;
                for (const auto& k : known) all += (all.empty() ? "{" : ", {") + k + "}";
                return "there's no {" + n + "} for it" + (all.empty() ? std::string() : ", only " + all);
            }
            if (known.contains("story") && !has.contains("story")) return "it has no {story}, so nobody would know what to tell";
            return {};
        }
    }

    void Load() {
        const auto  shipped = Ini::FromText("the built-in wording", Shipped::Wording());
        const auto  files = Ini::Read("wording");
        std::size_t changed = 0;
        for (const char* section : kSections) {
            const auto prefix = std::string(section) + ".";
            for (const auto& e : Ini::Keyed(shipped, section)) g_lines[prefix + e.key] = e.value;
            for (const auto& e : Ini::Keyed(files, section)) {
                auto it = g_lines.find(prefix + e.key);
                if (it == g_lines.end()) {
                    logger::warn("Wording: {} [{}] {}: there's no such line, so it does nothing", e.file, section, e.key);
                    continue;
                }
                if (e.value == it->second) continue;
                if (const auto why = Problem(e.value, it->second); !why.empty()) {
                    logger::warn("Wording: {} [{}] {}: {}. The built-in line is used instead of: {}", e.file, section, e.key, why, e.value);
                    continue;
                }
                logger::info("Wording: changed by {}: [{}] {} = {}", e.file, section, e.key, e.value);
                it->second = e.value;
                ++changed;
            }
        }
        for (const auto& [section, lines] : files.sections) {
            if (std::find(std::begin(kSections), std::end(kSections), section) == std::end(kSections)) {
                logger::warn("Wording: {}: there's no section [{}], so its lines do nothing", lines.front().file, section);
            }
        }
        if (changed) logger::info("Wording: {} of {} lines changed, the rest as shipped with {}", changed, g_lines.size(), RUMOURENGINE_VERSION);
        else logger::info("Wording: all {} lines as shipped with {}", g_lines.size(), RUMOURENGINE_VERSION);
    }

    std::string Say(std::string_view key, std::initializer_list<std::pair<std::string_view, std::string_view>> values) {
        const auto it = g_lines.find(key);
        if (it == g_lines.end()) {
            logger::error("Wording: no line {}", key);
            return {};
        }
        // In one pass, so a story with braces of its own is left alone.
        std::string      out;
        std::string_view rest = it->second;
        while (true) {
            const auto open = rest.find('{');
            const auto close = open == std::string_view::npos ? open : rest.find('}', open);
            if (close == std::string_view::npos) break;
            out += rest.substr(0, open);
            const auto name = rest.substr(open + 1, close - open - 1);
            const auto v = std::find_if(values.begin(), values.end(), [&](const auto& x) { return x.first == name; });
            out += v != values.end() ? v->second : rest.substr(open, close - open + 1);
            rest.remove_prefix(close + 1);
        }
        out += rest;
        return out;
    }
}
