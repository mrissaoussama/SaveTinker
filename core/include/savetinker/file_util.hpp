#pragma once

#include <cstdint>
#include <filesystem>
#include <span>
#include <system_error>
#include <vector>

namespace st {

// Moves `from` over `to`. Where rename does not replace an existing file (the 3DS SD card), the old file is moved
// aside first and put back if the move fails.
void replaceFile(const std::filesystem::path& from, const std::filesystem::path& to, std::error_code& error);

// Writes `data` to a temporary file in one call and moves it over `path`. False if anything failed; `path` is then
// unchanged. One call matters on 3DS, where a stream writes the SD card in small, slow pieces.
bool writeFileReplacing(const std::filesystem::path& path, std::span<const std::uint8_t> data);

// The whole file in one read, or nothing if it cannot be read. Same reason as above.
std::vector<std::uint8_t> readWholeFile(const std::filesystem::path& path);

// remove_all that closes each folder listing before deleting: the Switch SD card refuses to delete an open folder.
std::uintmax_t removeTree(const std::filesystem::path& path, std::error_code& error);

}
