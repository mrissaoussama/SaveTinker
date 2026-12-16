#include "ftp_service.hpp"

#include <algorithm>
#include <format>

#include "app.hpp"
#include "i18n.hpp"

namespace app {

namespace {

#ifdef __3DS__
constexpr int kMaxClients = 4;
constexpr std::uint64_t kMaxSaveFile = 16u << 20;
#else
constexpr int kMaxClients = 8;
constexpr std::uint64_t kMaxSaveFile = 128u << 20;
#endif

}

bool FtpService::start(App& app) {
    if (server_.running()) return true;
    const auto& settings = app.settings();
    st::ftp::ServerOptions options;
    options.port = static_cast<std::uint16_t>(settings.ftpPort);
    options.password = settings.ftpPassword;
    options.maxClients = kMaxClients;
#if !defined(__SWITCH__) && !defined(__3DS__)
    options.localOnly = !settings.ftpLan;
#endif
    std::vector<std::string> names;
    const auto sd = app.system().sdCardRoot();
    if (settings.ftpShareSd && !sd.empty()) {
        options.volumes.push_back({"sd", st::ftp::makeDirectoryVolume(sd)});
        names.push_back(tr("SD card"));
    }
    if (settings.ftpShareEditors) {
        options.volumes.push_back({"editors", st::ftp::makeDirectoryVolume(app.editors().root())});
        names.push_back(tr("Editors"));
    }
    if (settings.ftpShareSaves) {
        std::vector<st::ftp::GameFolder> games;
        for (const auto& title : app.titles()) {
            st::ftp::GameFolder game{title.info.name, title.info.name, {}};
            for (const auto& save : title.saves) game.saves.push_back({app.saveLabel(save), save});
            games.push_back(std::move(game));
        }
        st::ftp::SavesOptions saves{settings.autoBackup, static_cast<std::size_t>(std::max(1, settings.backupsToKeep)), kMaxSaveFile};
        options.volumes.push_back({"saves", st::ftp::makeSavesVolume(app.platform(), app.backups(), std::move(games), saves)});
        names.push_back(tr("Saves"));
    }
    if (options.volumes.empty()) {
        error_ = tr("Pick at least one thing to share.");
        return false;
    }
    if (auto started = server_.start(std::move(options)); !started) {
        error_ = trf("Cannot start: {}", started.error());
        app.log("ftp", error_);
        return false;
    }
    error_.clear();
    shared_.clear();
    for (const auto& name : names) shared_ += (shared_.empty() ? "" : ", ") + name;
    address_ = options.localOnly ? "127.0.0.1" : st::ftp::localAddress();
    seenChanges_ = 0;
    app.log("ftp", std::format("started on {}:{}", address_, server_.port()));
    return true;
}

void FtpService::stop(App& app) {
    if (!server_.running()) return;
    const int changes = server_.changes();
    for (const auto& line : server_.log()) app.log("ftp", line);
    server_.stop();
    app.log("ftp", "stopped");
    app.editors().invalidate();
    if (changes > 0) {
        app.reloadTitles();
        app.toast(changes == 1 ? tr("1 change made over FTP") : trf("{} changes made over FTP", changes));
    }
}

void FtpService::poll(App& app) {
    if (!server_.running()) return;
    const int changes = server_.changes();
    if (changes == seenChanges_) return;
    seenChanges_ = changes;
    app.editors().invalidate();
}

}
