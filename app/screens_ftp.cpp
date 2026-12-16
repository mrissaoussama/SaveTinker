#include <algorithm>
#include <charconv>
#include <format>

#include "app.hpp"
#include "i18n.hpp"
#include "ftp_service.hpp"
#include "ui.hpp"

namespace app {

namespace {

bool toggleRow(const char* id, const std::string& label, bool& value, const std::string& detail = {}) {
    const ImVec2 start = ImGui::GetCursorScreenPos();
    const float width = ImGui::GetContentRegionAvail().x;
    const bool activated = ui::row(id, label, detail).activated;
    if (activated) value = !value;
    ui::toggleSwitch(ImVec2(start.x + width - ImGui::GetFontSize() * 0.6f, start.y), ui::rowHeight(), value);
    return activated;
}

class FtpScreen : public Screen {
public:
    std::string title() const override { return "FTP"; }

    std::vector<Hint> hints(const App&) const override { return {{"A", tr("Select")}, {"B", tr("Back")}}; }

    void draw(App& app) override {
        if (app.ftp().running()) drawRunning(app);
        else drawStopped(app);
    }

private:
    void drawStopped(App& app) {
        auto& settings = app.settings();
        bool changed = false;
        ui::sectionTitle(tr("Share"));
        if (!app.system().sdCardRoot().empty()) changed |= toggleRow("##sd", tr("SD card"), settings.ftpShareSd);
        changed |= toggleRow("##editors", tr("Editors"), settings.ftpShareEditors);
        changed |= toggleRow("##saves", tr("Saves"), settings.ftpShareSaves);

        ui::sectionTitle(tr("Server"));
        if (ui::row("##port", tr("Port"), std::to_string(settings.ftpPort)).activated) {
            app.promptText({tr("Port"), std::to_string(settings.ftpPort), TextKind::Number, 5}, [](App& app, std::string text) {
                int port = 0;
                const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), port);
                if (error != std::errc() || end != text.data() + text.size() || port < 1 || port > 65535)
                    return app.toast(tr("Port must be 1 to 65535"), true);
                app.settings().ftpPort = port;
                app.saveSettings();
            });
        }
        if (ui::row("##password", tr("Password"), settings.ftpPassword.empty() ? tr("None") : "****").activated) {
            app.promptText({tr("Password (empty for none)"), settings.ftpPassword, TextKind::Text, 32}, [](App& app, std::string text) {
                app.settings().ftpPassword = std::move(text);
                app.saveSettings();
            });
        }
        changed |= toggleRow("##onstart", tr("Start with SaveTinker"), settings.ftpOnStart);
#if !defined(__SWITCH__) && !defined(__3DS__)
        changed |= toggleRow("##lan", tr("Allow other devices"), settings.ftpLan, settings.ftpLan ? "" : tr("This PC only"));
        if (settings.ftpLan && settings.ftpPassword.empty())
            ui::wrappedText(tr("No password: anyone on your network can read and change your saves."), ui::color::Warning);
#endif
        if (ui::row("##start", tr("Start server"), "", ui::color::Accent).activated && app.ftp().start(app)) ui::focusNextRow();
        if (changed) app.saveSettings();

        if (!app.ftp().error().empty()) ui::wrappedText(app.ftp().error(), ui::color::Danger);
        ImGui::Spacing();
        if (settings.ftpShareSaves)
            ui::dimText(settings.autoBackup ? tr("Each save is backed up before its first change.")
                                            : tr("Automatic backups are off: saves are changed without a backup."));
        ui::dimText(tr("The server keeps running when you leave this screen."));
    }

    void drawRunning(App& app) {
        const auto& settings = app.settings();
        const auto& ftp = app.ftp();
        ui::sectionTitle(tr("Connect to"));
        if (ftp.address().empty()) {
            ui::wrappedText(tr("No network address found. Is Wi-Fi on?"), ui::color::Warning);
        } else {
            const std::string url = std::format("ftp://{}:{}", ftp.address(), ftp.server().port());
            ImGui::TextUnformatted(url.c_str());
            ui::qrCode(url, ImGui::GetFontSize() * 5);
        }
        ui::row("##user", tr("User"), settings.ftpPassword.empty() ? tr("Any") : tr("Any, with the password"));
        if (settings.ftpPassword.empty() && ftp.address() != "127.0.0.1")
            ui::wrappedText(tr("No password: anyone on your network can read and change your saves."), ui::color::Warning);
        ui::row("##shared", tr("Shared"), ftp.shared());
        const int clients = ftp.server().clients();
        ui::row("##clients", tr("Connected"), clients == 1 ? tr("1 client") : trf("{} clients", clients),
                clients ? ui::color::Success : ui::color::TextDim);
        if (ui::row("##stop", tr("Stop server"), "", ui::color::Danger).activated) {
            app.ftp().stop(app);
            ui::focusNextRow();
        }

        ui::sectionTitle(tr("Activity"));
        const auto log = ftp.server().log();
        if (log.empty()) ui::dimText(tr("Nothing yet."));
        for (auto it = log.rbegin(); it != log.rend(); ++it) ui::dimText(*it);
    }
};

}

std::unique_ptr<Screen> makeFtpScreen() {
    return std::make_unique<FtpScreen>();
}

}
