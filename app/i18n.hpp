#pragma once

#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

#include "savetinker/i18n.hpp"

namespace app {

st::Translator& translator();

inline std::string tr(std::string_view text) {
    return std::string(translator().get(text));
}

constexpr const char* tr_noop(const char* text) {
    return text;
}

inline const char* trc(const char* text) {
    return translator().get(text).data();
}

template <typename... Args>
std::string trf(std::string_view text, const Args&... args) {
    return translator().format(text, args...);
}

// Translates a message from the core ("backup failed: cannot open x"): each "a: b" part and known leading words
// are looked up on their own; paths and codes stay as they are. The first letter is made upper case.
std::string trError(std::string_view message);

void loadTranslations(const std::string& language, const std::filesystem::path& dataRoot);
std::vector<std::string> builtinLanguages();

}
