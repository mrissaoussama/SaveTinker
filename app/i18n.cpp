#include "i18n.hpp"

#include <algorithm>
#include <fstream>

#include "lang_data.hpp"

namespace app {

st::Translator& translator() {
    static st::Translator instance;
    return instance;
}

namespace {

// Errors the core and the console code return in English, for the translation files.
constexpr const char* kCoreMessages[] = {
    tr_noop("backup failed"), tr_noop("restore failed"), tr_noop("export failed"), tr_noop("install failed"),
    tr_noop("rename failed"), tr_noop("commit failed"), tr_noop("cannot open save data"), tr_noop("cannot list the save"),
    tr_noop("cannot reopen the save"), tr_noop("cannot read game file"), tr_noop("cannot read"), tr_noop("cannot write"),
    tr_noop("cannot open"), tr_noop("cannot replace"), tr_noop("cannot remove"), tr_noop("save not found"),
    tr_noop("save file not found"), tr_noop("missing file"), tr_noop("no such file"), tr_noop("not a folder"),
    tr_noop("the game is running; close it first"), tr_noop("the game is still running; close it from the HOME menu first"),
    tr_noop("another save is still open"), tr_noop("the DS cartridge was removed"), tr_noop("cannot reach the card slot (pxi:dev)"),
    tr_noop("cannot remove the cartridge save"), tr_noop("the save is full and cannot grow"), tr_noop("the save file is missing"),
    tr_noop("the backup has no files"), tr_noop("the backup record cannot be read"), tr_noop("the backup record cannot be read back"),
    tr_noop("the folder has no files"), tr_noop("network unavailable"), tr_noop("not downloaded yet"), tr_noop("checksum mismatch"),
    tr_noop("checksum mismatch, update not installed"), tr_noop("checksum mismatch, the download may be corrupt or tampered with"),
    tr_noop("no update source configured for this build"), tr_noop("editor not installed"),
    tr_noop("reading game files is not supported on this console"), tr_noop("nothing to undo"), tr_noop("nothing to redo"),
    tr_noop("out of memory"), tr_noop("script ran out of memory"), tr_noop("unsafe path in save"),
    tr_noop("the save reads back different from what was written"), tr_noop("restore the backup"),
};

std::string translatePart(std::string_view part) {
    if (part.empty()) return {};
    const auto whole = translator().get(part);
    if (whole != part) return std::string(whole);
    // A known message followed by details ("cannot open save:/a.bin"): the longest one that fits.
    std::string_view best;
    for (const std::string_view key : kCoreMessages) {
        if (key.size() > best.size() && part.size() > key.size() && part.starts_with(key) && (part[key.size()] == ' ' || part[key.size()] == '('))
            best = key;
    }
    if (best.empty()) return std::string(part);
    return std::string(translator().get(best)) + std::string(part.substr(best.size()));
}

}

std::string trError(std::string_view message) {
    std::string out;
    // Parts are split at ": " and at "; " so a reason and its advice are looked up on their own.
    while (!message.empty()) {
        const auto colon = message.find(": ");
        const auto part = message.substr(0, colon);
        std::string translated = translatePart(part);
        if (translated == part && part.find("; ") != std::string_view::npos && translator().get(part) == part) {
            const auto semi = part.find("; ");
            translated = translatePart(part.substr(0, semi)) + "; " + translatePart(part.substr(semi + 2));
        }
        out += translated;
        if (colon == std::string_view::npos) break;
        out += ": ";
        message.remove_prefix(colon + 2);
    }
    if (!out.empty() && out[0] >= 'a' && out[0] <= 'z') out[0] = static_cast<char>(out[0] - 'a' + 'A');
    return out;
}

void loadTranslations(const std::string& language, const std::filesystem::path& dataRoot) {
    auto& active = translator();
    active.clear();
    if (language == "en") return;
    for (const auto& [code, json] : kBuiltinLanguages)
        if (code == language) active.load(json);
    std::ifstream stream(dataRoot / "lang" / (language + ".json"), std::ios::binary);
    if (stream) active.load(std::string(std::istreambuf_iterator<char>(stream), {}));
}

std::vector<std::string> builtinLanguages() {
    std::vector<std::string> codes{"en"};
    for (const auto& [code, json] : kBuiltinLanguages) codes.emplace_back(code);
    return codes;
}

}
