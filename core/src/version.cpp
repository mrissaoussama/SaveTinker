#include "savetinker/version.hpp"

#include <algorithm>
#include <charconv>

namespace st {

namespace {

std::string_view trim(std::string_view text) {
    while (!text.empty() && text.front() == ' ') text.remove_prefix(1);
    while (!text.empty() && text.back() == ' ') text.remove_suffix(1);
    return text;
}

bool isNumeric(std::string_view id) {
    return !id.empty() && std::ranges::all_of(id, [](unsigned char c) { return c >= '0' && c <= '9'; });
}

// Semver pre-release order: dot-separated identifiers, numbers compared by value and below words.
std::strong_ordering comparePreRelease(std::string_view a, std::string_view b) {
    while (true) {
        if (a.empty() || b.empty()) return !a.empty() <=> !b.empty();
        const auto aEnd = std::min(a.find('.'), a.size());
        const auto bEnd = std::min(b.find('.'), b.size());
        std::string_view x = a.substr(0, aEnd), y = b.substr(0, bEnd);
        const bool xNumber = isNumeric(x), yNumber = isNumeric(y);
        if (xNumber != yNumber) return xNumber ? std::strong_ordering::less : std::strong_ordering::greater;
        if (xNumber) {
            // Compared as digit strings so long numbers cannot overflow.
            while (x.size() > 1 && x.front() == '0') x.remove_prefix(1);
            while (y.size() > 1 && y.front() == '0') y.remove_prefix(1);
            if (auto order = x.size() <=> y.size(); order != 0) return order;
        }
        if (auto order = x.compare(y) <=> 0; order != 0) return order;
        a.remove_prefix(std::min(aEnd + 1, a.size()));
        b.remove_prefix(std::min(bEnd + 1, b.size()));
    }
}

}

std::optional<Version> Version::parse(std::string_view text) {
    text = trim(text);
    if (!text.empty() && (text.front() == 'v' || text.front() == 'V')) text.remove_prefix(1);
    if (text.empty()) return std::nullopt;

    // Build metadata ("+build.5") takes no part in comparison.
    if (auto plus = text.find('+'); plus != std::string_view::npos) {
        if (plus + 1 == text.size()) return std::nullopt;
        text = text.substr(0, plus);
    }

    Version version;
    if (auto dash = text.find('-'); dash != std::string_view::npos) {
        version.preRelease = std::string(text.substr(dash + 1));
        text = text.substr(0, dash);
        const auto& tag = version.preRelease;
        if (tag.empty() || tag.front() == '.' || tag.back() == '.' || tag.find("..") != std::string::npos) return std::nullopt;
    }
    if (text.empty()) return std::nullopt;

    while (true) {
        const auto dot = text.find('.');
        const auto piece = text.substr(0, dot);
        int number = 0;
        auto [end, error] = std::from_chars(piece.data(), piece.data() + piece.size(), number);
        if (error != std::errc{} || end != piece.data() + piece.size() || piece.empty()) return std::nullopt;
        version.parts.push_back(number);
        if (dot == std::string_view::npos) break;
        text = text.substr(dot + 1);
    }
    return version;
}

std::string Version::toString() const {
    std::string out;
    for (std::size_t i = 0; i < parts.size(); ++i) {
        if (i) out += '.';
        out += std::to_string(parts[i]);
    }
    if (!preRelease.empty()) out += "-" + preRelease;
    return out;
}

std::strong_ordering Version::operator<=>(const Version& other) const {
    const std::size_t count = std::max(parts.size(), other.parts.size());
    for (std::size_t i = 0; i < count; ++i) {
        const int mine = i < parts.size() ? parts[i] : 0;
        const int theirs = i < other.parts.size() ? other.parts[i] : 0;
        if (auto order = mine <=> theirs; order != 0) return order;
    }
    if (preRelease.empty() != other.preRelease.empty())
        return preRelease.empty() ? std::strong_ordering::greater : std::strong_ordering::less;
    return comparePreRelease(preRelease, other.preRelease);
}

bool versionMatches(std::string_view pattern, std::string_view versionText) {
    pattern = trim(pattern);
    if (pattern == "*") return true;
    const auto version = Version::parse(versionText);
    if (!version) return trim(versionText) == pattern;

    if (auto separator = pattern.find(" - "); separator != std::string_view::npos) {
        const auto low = Version::parse(pattern.substr(0, separator));
        const auto high = Version::parse(pattern.substr(separator + 3));
        return low && high && *version >= *low && *version <= *high;
    }

    struct Operator { std::string_view token; bool (*test)(std::strong_ordering); };
    static constexpr Operator operators[] = {
        {">=", [](std::strong_ordering o) { return o >= 0; }},
        {"<=", [](std::strong_ordering o) { return o <= 0; }},
        {">", [](std::strong_ordering o) { return o > 0; }},
        {"<", [](std::strong_ordering o) { return o < 0; }},
    };
    for (const auto& op : operators) {
        if (pattern.starts_with(op.token)) {
            const auto bound = Version::parse(pattern.substr(op.token.size()));
            return bound && op.test(*version <=> *bound);
        }
    }
    const auto exact = Version::parse(pattern);
    return exact && *version == *exact;
}

}
