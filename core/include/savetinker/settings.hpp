#pragma once

#include <filesystem>
#include <string>
#include <vector>

namespace st {

struct RepoEntry {
    std::string url;
    bool enabled = true;
};

// A save file or folder added by hand. An empty title id is made from the path.
struct SaveLocation {
    std::string path;
    std::string name;
    std::string platform = "pc";
    std::string titleId;
};

struct Settings {
    bool autoBackup = true;
    int backupsToKeep = 10;
    float uiScale = 1.0f;
    std::string language = "auto";
    bool checkUpdatesOnStart = true;
    std::string skippedVersion;
    // Games tab order: name, recent, editors, saves or title_id.
    std::string gameSort = "name";
    // Editors tab order: status (updatable, then available, then installed), name, or console.
    std::string editorSort = "status";
    // Leaves out saves of the console's own programs (Switch title ids below 0100000000010000 or from 8000...).
    bool hideSystemSaves = true;
    // A game with one save and one editor made for it opens straight into that editor.
    bool openEditorDirectly = false;
    std::vector<RepoEntry> repos;
    // Folders searched for loose save files (GBA, DS). Empty means the platform defaults.
    std::vector<std::string> saveFolders;
    std::vector<SaveLocation> saveLocations;
    // FTP server: what it shares, its port and an optional password (empty: anyone on the network).
    bool ftpShareSd = false;
    bool ftpShareEditors = true;
    bool ftpShareSaves = true;
    int ftpPort = 5000;
    std::string ftpPassword;
    bool ftpOnStart = false;
    // PC: accept connections from other devices, not only from this computer.
    bool ftpLan = false;
};

// `defaultRepos` fill the repository list when the file has none yet (first start). Once saved, the list is
// the user's: removing a default repository keeps it removed.
Settings loadSettings(const std::filesystem::path& path, const std::vector<std::string>& defaultRepos = {});
bool saveSettings(const std::filesystem::path& path, const Settings& settings);

}
