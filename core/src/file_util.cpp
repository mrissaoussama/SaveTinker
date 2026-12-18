#include "savetinker/file_util.hpp"

#include <algorithm>
#include <cstdio>

namespace st {

namespace fs = std::filesystem;

void replaceFile(const fs::path& from, const fs::path& to, std::error_code& error) {
    // A folder in the way stays; some rename implementations would replace it.
    if (fs::exists(to, error) && !fs::is_regular_file(to, error)) {
        error = std::make_error_code(std::errc::is_a_directory);
        return;
    }
    fs::rename(from, to, error);
    // Only ever moves a file aside, never a folder in the way.
    if (!error || !fs::is_regular_file(to)) return;
    fs::path aside = to;
    aside += ".old";
    std::error_code ignored;
    fs::remove(aside, ignored);
    fs::rename(to, aside, error);
    if (error) return;
    fs::rename(from, to, error);
    if (error) {
        fs::rename(aside, to, ignored);
        return;
    }
    fs::remove(aside, ignored);
}

std::vector<std::uint8_t> readWholeFile(const fs::path& path) {
    std::vector<std::uint8_t> data;
    std::FILE* file = std::fopen(path.string().c_str(), "rb");
    if (!file) return data;
    if (std::fseek(file, 0, SEEK_END) == 0) {
        const long size = std::ftell(file);
        if (size > 0 && std::fseek(file, 0, SEEK_SET) == 0) {
            data.resize(static_cast<std::size_t>(size));
            std::setvbuf(file, nullptr, _IONBF, 0);
            if (std::fread(data.data(), 1, data.size(), file) != data.size()) data.clear();
        }
    }
    std::fclose(file);
    return data;
}

bool writeFileReplacing(const fs::path& path, std::span<const std::uint8_t> data) {
    std::error_code error;
    fs::create_directories(path.parent_path(), error);
    fs::path temporary = path;
    temporary += ".tmp";
    std::FILE* file = std::fopen(temporary.string().c_str(), "wb");
    if (!file) return false;
    std::setvbuf(file, nullptr, _IOFBF, std::max<std::size_t>(data.size(), 4096));
    const bool written = std::fwrite(data.data(), 1, data.size(), file) == data.size();
    if (std::fclose(file) != 0 || !written) {
        fs::remove(temporary, error);
        return false;
    }
    replaceFile(temporary, path, error);
    if (!error) return true;
    std::error_code ignored;
    fs::remove(temporary, ignored);
    return false;
}

std::uintmax_t removeTree(const fs::path& path, std::error_code& error) {
    error.clear();
    const auto status = fs::symlink_status(path, error);
    if (error) {
        if (error == std::errc::no_such_file_or_directory) error.clear();
        return 0;
    }
    if (status.type() == fs::file_type::not_found) return 0;
    std::uintmax_t removed = 0;
    if (status.type() == fs::file_type::directory) {
        std::vector<fs::path> children;
        {
            fs::directory_iterator it(path, error);
            if (error) return removed;
            for (; it != fs::directory_iterator(); it.increment(error)) {
                if (error) return removed;
                children.push_back(it->path());
            }
            if (error) return removed;
        }
        for (const auto& child : children) {
            removed += removeTree(child, error);
            if (error) return removed;
        }
    }
    if (!fs::remove(path, error) || error) return removed;
    return removed + 1;
}

}
