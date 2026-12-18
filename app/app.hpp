#pragma once

#include <chrono>
#include <atomic>
#include <deque>
#include <filesystem>
#include <functional>
#include <future>
#include <map>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "savetinker/backup.hpp"
#include "savetinker/editor_store.hpp"
#include "savetinker/editor_template.hpp"
#include "savetinker/file_saves.hpp"
#include "savetinker/network.hpp"
#include "savetinker/platform.hpp"
#include "savetinker/repository.hpp"
#include "savetinker/settings.hpp"
#include <imgui.h>

#include "system.hpp"
#include "textures.hpp"

namespace app {

class App;

struct Hint {
    std::string button;
    std::string label;
};

class Screen {
public:
    virtual ~Screen() = default;
    virtual std::string title() const = 0;
    virtual void draw(App& app) = 0;
    virtual std::vector<Hint> hints(const App& app) const = 0;
    virtual bool requestClose(App&) { return true; }
    virtual bool unsaved() const { return false; }

    ImGuiID savedFocus = 0;
};

struct TitleEntry {
    st::TitleInfo info;
    std::vector<st::SaveInfo> saves;
};

struct Progress {
    std::atomic<std::uint64_t> done{0};
    std::atomic<std::uint64_t> total{0};
    // Counts items (saves) instead of bytes.
    std::atomic<bool> items{false};
};

// ASCII case-insensitive order, for names.
bool lessNoCase(std::string_view a, std::string_view b);

class FtpService;

class App {
public:
    App(System& system, bool consoleGlyphs);
    ~App();

    void frame();
    bool running() const { return running_; }
    void quit() { running_ = false; }

    System& system() { return system_; }
    const System& system() const { return system_; }
    st::Platform& platform() { return *platform_; }
    st::Settings& settings() { return settings_; }
    FtpService& ftp() { return *ftp_; }
    // Changes when the game list, installed editors or repositories change; screens key their caches on it.
    std::uint64_t listRevision() const { return titlesRevision_ * 1000003 + catalogRevision_ * 1009 + editors_.revision(); }
    const st::Settings& settings() const { return settings_; }
    void saveSettings();
    st::EditorStore& editors() { return editors_; }
    st::BackupManager& backups() { return backups_; }
    st::RepoManager& repoManager() { return repoManager_; }
    st::RepoCatalog& catalog() { return catalog_; }
    std::vector<st::RepoStatus>& repoStatuses() { return repoStatuses_; }
    st::AppUpdater& updater() { return updater_; }
    Textures& textures() { return textures_; }

    const std::vector<TitleEntry>& titles() const { return titles_; }
    const TitleEntry* findTitle(const std::string& titleId) const;
    std::string userName(const std::string& userId) const;
    std::string saveLabel(const st::SaveInfo& save) const;
    // Scans games and saves in a background task, from the next frame on.
    void reloadTitles();

    void push(std::unique_ptr<Screen> screen);
    void pop();
    void replaceTop(std::unique_ptr<Screen> screen);

    void runTask(std::string label, std::function<std::function<void(App&)>(Progress&)> work);
    bool busy() const { return task_.has_value(); }
    // Runs `work` on a worker without blocking the screen; the result runs on the main thread when done.
    // Returns false when a job with the same `key` is still running.
    bool runBackground(std::string key, std::string label, std::function<std::function<void(App&)>()> work);
    bool backgroundRunning(const std::string& key) const;

    void promptText(TextRequest request, std::function<void(App&, std::string)> onDone);
    // Dialogs queue: one opened while another shows waits for it to close.
    // `destructive`: the confirm button is red, must be held, and Cancel has the focus.
    void confirm(std::string title, std::string message, std::string confirmLabel, std::function<void(App&)> onConfirm,
                 bool destructive = false);
    void choose(std::string title, std::string message, std::vector<std::pair<std::string, std::function<void(App&)>>> choices);
    void showMessage(std::string title, std::string message);
    void toast(std::string text, bool error = false);
    // Appends a line to <data>/logs/savetinker.log, kept under 512 KB.
    void log(const std::string& source, const std::string& text);
    std::filesystem::path logPath() const;

    void refreshRepos(bool notify);
    void checkAppUpdate(bool silent);

    std::string buttonGlyph(const std::string& button) const;
    bool consoleGlyphs() const { return consoleGlyphs_; }
    bool modalOpen() const;
    float scale() const { return scale_; }
    std::string language() const;
    void applyLanguage();
    void applySaveFolders();
    void addSaveLocation(const std::filesystem::path& path);
    // Games named by installed editors and by the repository catalog, for linking added saves.
    std::vector<st::GameTarget> knownGames();
    ImVec2 footerTextPosition() const { return footerLeft_; }
    float footerTextRoom() const { return footerRoom_; }

private:
    void applyStyle();
    void drawHeader(ImDrawList* draw, ImVec2 origin, float width, float height);
    void drawFooter(ImDrawList* draw, ImVec2 origin, float width, float height);
    void drawTask();
    void drawPrompt();
    void drawDialog();
    void drawToasts();
    void handleFooterTaps();
    void handleBack();

    struct Task {
        std::string label;
        std::shared_ptr<Progress> progress;
        std::future<std::function<void(App&)>> result;
    };
    struct Prompt {
        TextRequest request;
        std::function<void(App&, std::string)> onDone;
        std::string buffer;
        bool opened = false;
    };
    struct Dialog {
        std::string title;
        std::string message;
        std::string confirmLabel;
        std::function<void(App&)> onConfirm;
        bool opened = false;
        bool destructive = false;
        std::vector<std::pair<std::string, std::function<void(App&)>>> choices{};
        float held = 0.0f;
    };
    struct Toast {
        std::string text;
        bool error;
        double until;
    };

    System& system_;
    bool consoleGlyphs_;
    bool running_ = true;
    bool popupWasOpen_ = false;
    bool popupOpenAtEnd_ = false;
    float scale_ = 1.0f;
    float appliedScale_ = 0.0f;
    float pendingScale_ = 0.0f;
    std::chrono::steady_clock::time_point pendingSince_;
    ImVec2 footerLeft_{};
    float footerRoom_ = 0.0f;
    std::unique_ptr<st::Platform> platform_;
    std::filesystem::path settingsPath_;
    st::Settings settings_;
    st::EditorStore editors_;
    st::BackupManager backups_;
    std::unique_ptr<st::HttpClient> http_;
    std::unique_ptr<FtpService> ftp_;
    bool ftpStartPending_ = false;
    std::uint64_t titlesRevision_ = 0;
    std::uint64_t catalogRevision_ = 0;
    st::RepoManager repoManager_;
    st::RepoCatalog catalog_;
    std::vector<st::RepoStatus> repoStatuses_;
    st::AppUpdater updater_;
    Textures textures_;

    std::vector<TitleEntry> titles_;
    std::map<std::string, std::string> userNames_;
    std::vector<std::unique_ptr<Screen>> screens_;
    std::vector<std::unique_ptr<Screen>> retired_;
    std::optional<Task> task_;
    struct Job {
        std::string key;
        std::string label;
        std::future<std::function<void(App&)>> result;
    };
    std::vector<Job> jobs_;
    bool titleReloadPending_ = false;
    bool startupChecksPending_ = false;
    void startTitleReload();
    std::optional<Prompt> prompt_;
    std::deque<Dialog> dialogs_;
    std::vector<Toast> toasts_;
    struct FooterTarget {
        ImVec2 min;
        ImVec2 max;
        std::string button;
    };
    std::vector<FooterTarget> footerTargets_;
    ImGuiKey releaseFooterKey_ = ImGuiKey_None;
};

enum class FilePick { File, Folder, Either };

std::unique_ptr<Screen> makeMainScreen();
// Shares the SD card, editors and saves over FTP while it is open.
std::unique_ptr<Screen> makeFtpScreen();
// Reads a QR code with the camera and passes its text on.
std::unique_ptr<Screen> makeQrScreen(std::string prompt, std::function<void(App&, std::string)> onFound);
std::unique_ptr<Screen> makeFileBrowser(std::string title, FilePick pick, std::filesystem::path start,
                                        std::function<void(App&, const std::filesystem::path&)> onPick);
std::filesystem::path defaultBrowseFolder();
// The system's own dialog where there is one (PC), the file browser otherwise.
void pickPath(App& app, std::string title, FilePick pick, std::filesystem::path start,
              std::function<void(App&, const std::filesystem::path&)> onPick);
std::unique_ptr<Screen> makeGameScreen(const std::string& titleId);
std::unique_ptr<Screen> makeEditorScreen(App& app, const st::SaveInfo& save, const st::InstalledEditorInfo& editor);
std::unique_ptr<Screen> makeHexScreen(App& app, const st::SaveInfo& save);
std::unique_ptr<Screen> makeBackupsScreen(const st::SaveInfo& save);
std::unique_ptr<Screen> makeEditorDetailScreen(const std::string& editorId);
std::unique_ptr<Screen> makeRepoScreen(const std::string& repoUrl);
// The repository this build adds on first start (SAVETINKER_DEFAULT_REPO); empty when none.
std::string defaultRepoUrl();
std::unique_ptr<Screen> makeRepoEditorScreen(const std::string& repoUrl, const std::string& editorId);
std::unique_ptr<Screen> makeInspectScreen(std::string title, st::EditorPackage package,
                                          std::optional<st::EditorPackage> previous,
                                          std::function<void(App&)> installAction);

st::EditorTemplate& editorDraft(App& app, const std::string& titleId);
void storeEditorDraft(App& app, const std::string& titleId);
void discardEditorDraft(App& app, const std::string& titleId);
// True when a draft was stored for the game (an unsaved one in memory does not count).
bool hasEditorDraft(App& app, const std::string& titleId);
// The draft if there is one, without making an empty one.
const st::EditorTemplate* findEditorDraft(App& app, const std::string& titleId);
std::unique_ptr<Screen> makeFieldScreen(const std::string& titleId, st::TemplateField field, st::Bytes content,
                                        std::optional<std::size_t> index = std::nullopt);
std::unique_ptr<Screen> makeDraftScreen(const std::string& titleId);

}
