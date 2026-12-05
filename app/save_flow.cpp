#include "save_flow.hpp"

#include <format>
#include <map>

#include "i18n.hpp"
#include "ui.hpp"

namespace app {

std::expected<st::Document, std::string> loadSave(App& app, const st::SaveInfo& save) {
    auto mount = app.platform().mount(save);
    if (!mount) return std::unexpected(mount.error());
    try {
        return st::loadDocument(**mount, [&platform = app.platform(), save] { return platform.mount(save); });
    } catch (const std::exception& error) {
        return std::unexpected(trf("cannot read the save: {}", error.what()));
    }
}

std::expected<void, std::string> writeSave(App& app, SaveTarget& target, const st::Document& document, const std::string& reason) {
    auto mount = app.platform().mount(target.save);
    if (!mount) return std::unexpected(mount.error());
    // The backup copies the whole save; writing needs room for the edited files on top of that.
    std::uintmax_t needed = document.touchedSize();
    if (app.settings().autoBackup && !target.backedUp)
        for (const auto& name : document.fileNames()) needed += document.fileSize(name);
    std::error_code spaceError;
    const auto space = std::filesystem::space(app.platform().dataRoot(), spaceError);
    if (!spaceError && space.available < needed + (1u << 20))
        return std::unexpected(trf("Not enough space: {} needed, {} free.",
                                   ui::formatSize(needed), ui::formatSize(space.available)));
    if (app.settings().autoBackup && !target.backedUp) {
        auto record = app.backups().create(**mount, target.save, target.titleName, reason);
        if (!record) return std::unexpected(trf("backup failed, nothing was written: {}", record.error()));
        target.backedUp = true;
        app.backups().prune(target.save.titleId, target.save.slotName(), static_cast<std::size_t>(app.settings().backupsToKeep));
    }
    try {
        st::storeDocument(document, **mount);
    } catch (const std::exception& error) {
        return std::unexpected(trf("write failed: {}", error.what()));
    }
    return {};
}

void writeSaveAsync(App& app, SaveTarget& target, const st::Document& document, std::string reason, std::function<void(App&)> onDone) {
    app.runTask(tr("Writing save"), [&app, &target, &document, reason = std::move(reason),
                                     onDone = std::move(onDone)](Progress&) -> std::function<void(App&)> {
        auto written = writeSave(app, target, document, reason);
        if (!written) {
            return [error = written.error()](App& app) { app.showMessage(tr("Save not written"), error); };
        }
        return [onDone](App& app) {
            app.reloadTitles();
            app.toast(tr("Save written"));
            if (onDone) onDone(app);
        };
    });
}

bool drawReviewChanges(App& app, const st::Document& document, const std::function<void()>& onConfirm,
                       const std::vector<st::FieldChange>& fields, const std::function<void()>& onDiscard) {
    bool open = true;
    const bool closing = static_cast<bool>(onDiscard);
    const char* popupId = closing ? trc("Unsaved changes") : trc("Review changes");
    ImGui::SetNextWindowPos(ImGui::GetIO().DisplaySize * 0.5f, ImGuiCond_Always, ImVec2(0.5f, 0.5f));
    ImGui::SetNextWindowSize(ImVec2(ImGui::GetFontSize() * 30, ImGui::GetFontSize() * 20));
    if (!ImGui::IsPopupOpen(popupId)) ImGui::OpenPopup(popupId);
    if (ImGui::BeginPopupModal(popupId, nullptr, ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove)) {
        const auto ranges = document.changesSinceLoad();
        std::map<std::string, std::pair<std::size_t, std::size_t>> perFile;
        for (const auto& range : ranges) {
            perFile[range.file].first += 1;
            perFile[range.file].second += range.length;
        }
        ImGui::BeginChild("##changes", ImVec2(0, -ImGui::GetFrameHeightWithSpacing() * 1.4f));
        if (closing) ui::wrappedText(tr("Your edits have not been written to the save."), ui::color::Warning);
        if (ranges.empty()) {
            ui::dimText(tr("No changes."));
        }
        if (!fields.empty()) {
            ui::sectionTitle(tr("Values"));
            for (const auto& field : fields) {
                const std::string label = field.where.empty() ? field.label : field.where + " > " + field.label;
                ImGui::PushID(field.id.c_str());
                ui::row("##field", label, field.before + "  " + ui::glyph("\xE2\x86\x92", "->") + "  " + field.after, ui::color::Modified);
                ImGui::PopID();
            }
            ui::sectionTitle(tr("Files"));
        }
        for (const auto& [file, totals] : perFile) {
            ImGui::TextUnformatted(file.c_str());
            ImGui::SameLine();
            ui::dimText(trf("{} bytes in {} places", totals.second, totals.first));
        }
        const auto labels = document.appliedLabels();
        if (!labels.empty()) {
            ui::sectionTitle(tr("Edits"));
            for (const auto& label : labels) ImGui::BulletText("%s", label.c_str());
        }
        if (!app.settings().autoBackup) ui::wrappedText(tr("\nAutomatic backups are off."), ui::color::Warning);
        ImGui::EndChild();

        if (ImGui::IsWindowAppearing()) ImGui::SetKeyboardFocusHere();
        if (ui::primaryButton(closing ? trc("Write and close") : trc("Write save"))) {
            ImGui::CloseCurrentPopup();
            open = false;
            onConfirm();
        }
        ImGui::SameLine();
        if (closing && ImGui::Button(trc("Close without writing"))) {
            ImGui::CloseCurrentPopup();
            open = false;
            onDiscard();
        }
        if (closing) ImGui::SameLine();
        if (ImGui::Button(trc("Cancel")) || ui::pressed(ui::Button::B)) {
            ImGui::CloseCurrentPopup();
            open = false;
        }
        ImGui::EndPopup();
    }
    return open;
}

}
