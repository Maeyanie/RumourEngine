#include "Report.h"
#include "Shipped.h"
#include "SkyrimNet.h"

#include <fstream>
#include <map>
#include <optional>

namespace RumourEngine::Report {

    namespace {
        std::mutex                 g_lock;
        std::optional<std::string> g_last;  // as logged

        std::vector<std::string_view> Lines(std::string_view text) {
            std::vector<std::string_view> out;
            while (!text.empty()) {
                const auto end = text.find('\n');
                auto       line = text.substr(0, end);
                while (!line.empty() && (line.back() == '\r' || line.back() == ' ' || line.back() == '\t')) line.remove_suffix(1);
                out.push_back(line);
                text = end == std::string_view::npos ? std::string_view{} : text.substr(end + 1);
            }
            while (!out.empty() && out.back().empty()) out.pop_back();
            return out;
        }

        std::string ReadFile(const std::filesystem::path& p) {
            std::ifstream f(p, std::ios::binary);
            std::string   s{ std::istreambuf_iterator<char>(f), std::istreambuf_iterator<char>() };
            if (s.starts_with("\xEF\xBB\xBF")) s.erase(0, 3);
            return s;
        }

        std::string Utf8(const std::filesystem::path& p) {
            const auto s = p.generic_u8string();
            return std::string(s.begin(), s.end());
        }

        /** The whole of a changed copy, its new lines marked +, then the shipped lines it lacks; empty if it's the same. */
        std::string Compare(std::string_view shipped, std::string_view copy, int& added, int& gone) {
            const auto was = Lines(shipped), now = Lines(copy);
            if (was == now) return {};
            std::map<std::string_view, int> left;
            for (const auto l : was) ++left[l];
            std::string out;
            for (const auto l : now) {
                auto       it = left.find(l);
                const bool same = it != left.end() && it->second > 0;
                if (same) --it->second;
                else ++added;
                out += (same ? "\n    " : "\n  + ") + std::string(l);
            }
            for (const auto l : was) {
                if (auto& n = left[l]; n > 0) {
                    --n;
                    if (!gone++) out += "\n  Taken out:";
                    out += "\n  - " + std::string(l);
                }
            }
            return out;
        }
    }

    void Prompts() {
        const auto net = std::filesystem::current_path() / "Data" / "SKSE" / "Plugins" / "SkyrimNet";
        const auto roots = SkyrimNet::PromptRoots();
        const auto files = Shipped::Prompts();
        std::vector<std::string> changed, missing;
        std::size_t              same = 0;
        for (const auto& f : files) {
            int copies = 0, different = 0;
            for (const auto& root : roots) {
                std::error_code ec;
                const auto      path = root / std::filesystem::path(f.path);
                if (!std::filesystem::is_regular_file(path, ec)) continue;
                ++copies;
                int        added = 0, gone = 0;
                const auto text = Compare(f.text, ReadFile(path), added, gone);
                if (text.empty()) continue;
                ++different;
                // Two can be there at once: which one SkyrimNet uses is its own setting, the overlay's first.
                changed.push_back(fmt::format("Prompt {} isn't as shipped with {}, in {}: {} line(s) new or changed (+), {} taken out (-){}", f.path,
                                              RUMOURENGINE_VERSION, Utf8(root.lexically_relative(net)), added, gone, text));
            }
            if (!copies) missing.push_back(std::string(f.path));
            else if (!different) ++same;
        }
        std::string all;
        for (const auto& c : changed) all += c;
        for (const auto& m : missing) all += m;
        {
            std::lock_guard lk(g_lock);
            if (g_last == all) return;
            g_last = std::move(all);
        }
        logger::info("Prompts: {} of {} as shipped with {}", same, files.size(), RUMOURENGINE_VERSION);
        for (const auto& c : changed) logger::info("{}", c);
        for (const auto& m : missing) logger::warn("Prompt {} isn't in any folder SkyrimNet reads, so what needs it won't work", m);
    }
}
