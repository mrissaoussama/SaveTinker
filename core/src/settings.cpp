#include "savetinker/file_util.hpp"
#include "savetinker/settings.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <limits>
#include <fstream>
#include <nlohmann/json.hpp>

namespace st {

namespace {

// A hand-edited file with a wrong type falls back to the default for that one setting.
template <typename T>
T read(const nlohmann::json& object, const char* key, T fallback) {
    auto found = object.find(key);
    if (found == object.end()) return fallback;
    if constexpr (std::is_same_v<T, bool>) {
        return found->is_boolean() ? found->get<bool>() : fallback;
    } else if constexpr (std::is_same_v<T, std::string>) {
        return found->is_string() ? found->get<std::string>() : fallback;
    } else if constexpr (std::is_integral_v<T>) {
        if (!found->is_number_integer()) return fallback;
        const auto value = found->get<std::int64_t>();
        if (value < std::numeric_limits<T>::min() || value > std::numeric_limits<T>::max()) return fallback;
        return static_cast<T>(value);
    } else {
        if (!found->is_number()) return fallback;
        const auto value = found->get<double>();
        return std::isfinite(value) ? static_cast<T>(value) : fallback;
    }
}

}

Settings loadSettings(const std::filesystem::path& path, const std::vector<std::string>& defaultRepos) {
    Settings settings;
    for (const auto& url : defaultRepos)
        if (!url.empty()) settings.repos.push_back({url, true});
    std::ifstream stream(path);
    if (!stream) return settings;
    const auto root = nlohmann::json::parse(stream, nullptr, false);
    if (!root.is_object()) return settings;

    settings.autoBackup = read(root, "auto_backup", settings.autoBackup);
    settings.openEditorDirectly = read(root, "open_editor_directly", settings.openEditorDirectly);
    settings.backupsToKeep = std::clamp(read(root, "backups_to_keep", settings.backupsToKeep), 1, 100);
    settings.uiScale = std::clamp(read(root, "ui_scale", settings.uiScale), 0.6f, 2.0f);
    settings.language = read(root, "language", settings.language);
    settings.checkUpdatesOnStart = read(root, "check_updates_on_start", settings.checkUpdatesOnStart);
    settings.skippedVersion = read(root, "skipped_version", settings.skippedVersion);
    settings.gameSort = read(root, "game_sort", settings.gameSort);
    settings.editorSort = read(root, "editor_sort", settings.editorSort);
    settings.hideSystemSaves = read(root, "hide_system_saves", settings.hideSystemSaves);
    settings.ftpShareSd = read(root, "ftp_share_sd", settings.ftpShareSd);
    settings.ftpShareEditors = read(root, "ftp_share_editors", settings.ftpShareEditors);
    settings.ftpShareSaves = read(root, "ftp_share_saves", settings.ftpShareSaves);
    if (const int port = read(root, "ftp_port", settings.ftpPort); port >= 1 && port <= 65535) settings.ftpPort = port;
    settings.ftpPassword = read(root, "ftp_password", settings.ftpPassword);
    settings.ftpOnStart = read(root, "ftp_on_start", settings.ftpOnStart);
    settings.ftpLan = read(root, "ftp_lan", settings.ftpLan);
    if (auto folders = root.find("save_folders"); folders != root.end() && folders->is_array())
        for (const auto& folder : *folders)
            if (folder.is_string()) settings.saveFolders.push_back(folder.get<std::string>());
    if (auto locations = root.find("save_locations"); locations != root.end() && locations->is_array()) {
        for (const auto& item : *locations) {
            if (!item.is_object()) continue;
            SaveLocation location{read(item, "path", std::string()), read(item, "name", std::string()),
                                  read(item, "platform", std::string("pc")), read(item, "title_id", std::string())};
            if (!location.path.empty()) settings.saveLocations.push_back(std::move(location));
        }
    }
    if (auto repos = root.find("repos"); repos != root.end() && repos->is_array()) {
        settings.repos.clear();
        for (const auto& repo : *repos) {
            if (!repo.is_object()) continue;
            RepoEntry entry{read(repo, "url", std::string()), read(repo, "enabled", true)};
            if (!entry.url.empty()) settings.repos.push_back(std::move(entry));
        }
    }
    return settings;
}

bool saveSettings(const std::filesystem::path& path, const Settings& settings) {
    nlohmann::json repos = nlohmann::json::array();
    for (const auto& repo : settings.repos) repos.push_back({{"url", repo.url}, {"enabled", repo.enabled}});
    nlohmann::json locations = nlohmann::json::array();
    for (const auto& location : settings.saveLocations)
        locations.push_back({{"path", location.path}, {"name", location.name}, {"platform", location.platform}, {"title_id", location.titleId}});
    const nlohmann::json root = {
        {"auto_backup", settings.autoBackup},
        {"open_editor_directly", settings.openEditorDirectly},
        {"backups_to_keep", settings.backupsToKeep},
        {"ui_scale", settings.uiScale},
        {"language", settings.language},
        {"check_updates_on_start", settings.checkUpdatesOnStart},
        {"skipped_version", settings.skippedVersion},
        {"game_sort", settings.gameSort},
        {"editor_sort", settings.editorSort},
        {"hide_system_saves", settings.hideSystemSaves},
        {"ftp_share_sd", settings.ftpShareSd},
        {"ftp_share_editors", settings.ftpShareEditors},
        {"ftp_share_saves", settings.ftpShareSaves},
        {"ftp_port", settings.ftpPort},
        {"ftp_password", settings.ftpPassword},
        {"ftp_on_start", settings.ftpOnStart},
        {"ftp_lan", settings.ftpLan},
        {"repos", repos},
        {"save_folders", settings.saveFolders},
        {"save_locations", locations},
    };
    const std::string text = root.dump(2);
    return writeFileReplacing(path, std::span(reinterpret_cast<const std::uint8_t*>(text.data()), text.size()));
}

}
