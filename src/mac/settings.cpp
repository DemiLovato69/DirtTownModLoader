#include "settings.h"

#include <charconv>
#include <cstdio>
#include <cstdlib>
#include <string_view>

namespace titan {
namespace {

std::string_view trim(std::string_view text) {
    const auto first = text.find_first_not_of(" \t\r");
    if (first == text.npos) return {};
    return text.substr(first, text.find_last_not_of(" \t\r") - first + 1);
}

// shortcut: accept decimal integers and fractions only; use a TOML library if richer syntax is needed.
bool number(std::string_view text, double& result) {
    if (text.empty()) return false;
    std::size_t i = 0;
    if (text[i] == '+' || text[i] == '-') {
        ++i;
        if (i == text.size()) return false;
    }
    const auto start = i;
    while (i < text.size() && text[i] >= '0' && text[i] <= '9')
        ++i;
    if (i == start || (i - start > 1 && text[start] == '0')) return false;
    if (i < text.size() && text[i] == '.') {
        const auto fraction = ++i;
        while (i < text.size() && text[i] >= '0' && text[i] <= '9') ++i;
        if (i == fraction) return false;
    }
    if (i != text.size()) return false;
    const char* first = text.data() + (text.front() == '+' ? 1 : 0);
    const char* last = text.data() + text.size();
    const auto parsed = std::from_chars(first, last, result, std::chars_format::fixed);
    return parsed.ec == std::errc{} && parsed.ptr == last;
}

Settings load() noexcept {
    Settings result;
    const char* path = std::getenv("DIRT_TOWN_CRUSHER_CONFIG");
    if (!path || !*path) return result;
    std::FILE* file = std::fopen(path, "rb");
    if (!file) return result;

    enum class Section { None, Titan, Tracked, Gmm, Diagnostics } section = Section::None;
    char buffer[1024];
    unsigned line = 0;
    for (;;) {
        std::size_t size = 0;
        bool invalid = false;
        int ch;
        while ((ch = std::fgetc(file)) != EOF && ch != '\n') {
            if (ch == 0 || size == sizeof(buffer)) invalid = true;
            else if (!invalid) buffer[size++] = static_cast<char>(ch);
        }
        if (ch == EOF && size == 0 && !invalid) break;
        ++line;
        auto text = trim(std::string_view(buffer, size));
        if (invalid) {
            section = Section::None;
        } else {
            text = trim(text.substr(0, text.find('#')));
            if (text.empty()) continue;
            if (text.front() == '[') {
                section = text == "[titan_xr]" ? Section::Titan :
                    text == "[tracked_crusher]" ? Section::Tracked :
                    text == "[gmm_mega_crusher]" ? Section::Gmm :
                    text == "[diagnostics]" ? Section::Diagnostics : Section::None;
                if (section != Section::None) continue;
            } else {
                const auto equal = text.find('=');
                const auto key = trim(text.substr(0, equal));
                const auto value = equal == text.npos ? std::string_view{} : trim(text.substr(equal + 1));
                double* target = nullptr;
                double max = 3;
                double min = 0.5;
                bool* flag = nullptr;
                if (section == Section::Titan && key == "processing_speed") target = &result.titanSpeed;
                else if (section == Section::Titan && key == "conveyor_speed") target = &result.titanConveyor;
                else if (section == Section::Titan && key == "rock_yield") { target = &result.titanYield; min = 1; }
                else if (section == Section::Tracked && key == "processing_speed") { target = &result.trackedSpeed; max = 2; }
                else if (section == Section::Tracked && key == "rock_yield") { target = &result.trackedYield; min = 1; }
                else if (section == Section::Tracked && key == "enabled") flag = &result.trackedEnabled;
                else if (section == Section::Gmm && key == "processing_speed") { target = &result.gmmSpeed; max = 2; }
                else if (section == Section::Gmm && key == "rock_yield") { target = &result.gmmYield; min = 1; }
                else if (section == Section::Gmm && key == "enabled") flag = &result.gmmEnabled;
                else if (section == Section::Diagnostics && key == "processing_stats") flag = &result.processingStats;
                double parsed;
                if (target && number(value, parsed) && parsed >= min && parsed <= max) {
                    *target = parsed;
                    continue;
                }
                if (flag && (value == "true" || value == "false")) {
                    *flag = value == "true";
                    continue;
                }
            }
        }
        std::fprintf(stderr, "Titan: invalid crusher config line %u; ignored\n", line);
    }
    if (std::ferror(file)) {
        std::fprintf(stderr, "Titan: error reading crusher config; using defaults\n");
        result = Settings{};
    }
    std::fclose(file);
    return result;
}

} // namespace

const Settings& settings() noexcept {
    static const Settings value = load();
    return value;
}

} // namespace titan
