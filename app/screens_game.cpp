#include <algorithm>
#include <format>

#include "app.hpp"
#include "i18n.hpp"
#include "save_flow.hpp"
#include "savetinker/file_saves.hpp"
#include "savetinker/manifest.hpp"
#include "ui.hpp"

namespace app {

namespace {

class GameScreen : public Screen {
public:
    explicit GameScreen(std::string titleId) : titleId_(std::move(titleId)) {}

    std::string title() const override { return name_; }

    std::vector<Hint> hints(const App&) const override {
        std::vector<Hint> hints = {{"A", tr("Select")}};
        if (!focusedEditor_.empty()) hints.push_back({"X", tr("Details")});
        hints.push_back({"Y", tr("Back up all")});
        hints.push_back({"B", tr("Back")});
        return hints;
    }

    void draw(App& app) override {
        const auto* entry = app.findTitle(titleId_);
        if (!entry) {
            ui::emptyState(tr("No saves left"));
            return;
        }
        name_ = entry->info.name;
        focusedEditor_.clear();
        if (!app.modalOpen() && ui::pressed(ui::Button::Y)) confirmBackUpAll(app, *entry);

        drawInfo(app, *entry);
        const auto running = app.platform().runningTitleId();
        if (running && (running->empty() || *running == titleId_))
            ui::wrappedText(tr("Game running"), ui::color::Warning);

        ui::sectionTitle(tr("Saves"));
        for (const auto& save : entry->saves) {
            const std::string id = save.slotName();
            if (ui::row(id.c_str(), app.saveLabel(save), ui::formatSize(save.size)).activated) {
                selected_ = save;
                ImGui::OpenPopup("##saveactions");
            }
        }
        drawSaveActions(app, *entry);

        auto installed = app.editors().forGame(entry->info.platform, titleId_);
        const auto generic = std::ranges::stable_partition(installed, [&](const st::InstalledEditorInfo& editor) {
            return !editor.manifest.findGame(entry->info.platform, titleId_)->generic();
        });
        const auto genericCount = static_cast<std::size_t>(std::ranges::distance(generic));
        ui::sectionTitle(tr("Editors"));
        if (installed.size() == genericCount)
            ui::dimText(tr("No editor for this game."));
        for (std::size_t i = 0; i < installed.size(); ++i) {
            const auto& editor = installed[i];
            if (i == installed.size() - genericCount) {
                ui::sectionTitle(tr("Generic editors"));
            }
            const auto* game = editor.manifest.findGame(entry->info.platform, titleId_);
            const bool supported = !game || entry->info.displayVersion.empty() || game->supportsVersion(entry->info.displayVersion);
            const auto result = ui::row(("ed-" + editor.manifest.id).c_str(), editor.manifest.name,
                                        supported ? "v" + editor.manifest.version : trf("Not tested with v{}", entry->info.displayVersion),
                                        supported ? ui::color::TextDim : ui::color::Warning);
            if (result.focused) focusedEditor_ = editor.manifest.id;
            // A opens the editor, as in the save menu; X shows its details.
            if (result.activated) chooseSaveFor(app, *entry, editor);
            if (result.focused && !app.modalOpen() && ui::pressed(ui::Button::X)) app.push(makeEditorDetailScreen(editor.manifest.id));
        }
        if (ui::row("##creator", tr("Create an editor"), hasEditorDraft(app, titleId_)
                        ? trf("draft, {} fields", editorDraft(app, titleId_).fields.size()) : "").activated)
            app.push(makeDraftScreen(titleId_));

        auto matches = app.catalog().findEditors(entry->info.platform, titleId_, entry->info.displayVersion);
        // Game-specific editors before generic ones.
        std::ranges::stable_partition(matches, [&](const auto& match) {
            const auto* game = match.editor->findGame(entry->info.platform, titleId_);
            return game && !game->generic();
        });
        if (!matches.empty()) {
            ui::sectionTitle(tr("In your repositories"));
            for (const auto& match : matches) {
                const std::string id = match.repo->url + "/" + match.editor->id;
                std::string value = match.versionSupported ? match.repo->index.name : trf("other version  \xC2\xB7  {}", match.repo->index.name);
                if (match.editor->needsNewerApp()) value = tr("needs a newer SaveTinker");
                else if (match.editor->findGame(entry->info.platform, titleId_)->generic()) value = trf("generic  \xC2\xB7  {}", value);
                if (ui::row(id.c_str(), match.editor->name + "  v" + match.editor->version, value).activated)
                    app.push(makeRepoEditorScreen(match.repo->url, match.editor->id));
            }
        } else if (ui::row("##search", tr("Refresh repositories"), "", ui::color::Accent).activated) {
            app.refreshRepos(true);
        }
    }

private:
    void drawInfo(App& app, const TitleEntry& entry) {
        const float iconSize = ImGui::GetFontSize() * 4.5f;
        ui::iconTile(app.textures().get(titleId_, entry.info.icon), entry.info.name, iconSize);
        ImGui::SameLine();
        ImGui::BeginGroup();
        ImGui::Dummy(ImVec2(0, ImGui::GetFontSize() * 0.2f));
        ImGui::TextUnformatted(entry.info.name.c_str());
        if (!entry.info.publisher.empty()) ui::dimText(entry.info.publisher);
        std::string detail = st::platformDisplayName(entry.info.platform) + "  \xC2\xB7  " + titleId_;
        if (!entry.info.displayVersion.empty()) detail += "  \xC2\xB7  v" + entry.info.displayVersion;
        ui::dimText(detail);
        ImGui::EndGroup();
    }

    void drawSaveActions(App& app, const TitleEntry& entry) {
        ImGui::SetNextWindowPos(ImGui::GetIO().DisplaySize * 0.5f, ImGuiCond_Appearing, ImVec2(0.5f, 0.5f));
        ImGui::SetNextWindowSize(ImVec2(ImGui::GetFontSize() * 24, 0));
        ImGui::SetNextWindowSizeConstraints(ImVec2(0, 0), ImVec2(ImGui::GetIO().DisplaySize.x * 0.8f, ImGui::GetIO().DisplaySize.y * 0.8f));
        if (!ImGui::BeginPopup("##saveactions")) return;
        ui::sectionTitle(app.saveLabel(selected_));
        auto editors = app.editors().forGame(entry.info.platform, titleId_);
        std::ranges::stable_partition(editors, [&](const st::InstalledEditorInfo& editor) {
            return !editor.manifest.findGame(entry.info.platform, titleId_)->generic();
        });
        for (const auto& editor : editors) {
            if (ui::row(("open-" + editor.manifest.id).c_str(), editor.manifest.name).activated) {
                ImGui::CloseCurrentPopup();
                openEditor(app, entry, selected_, editor);
            }
        }
        if (ui::row("##hex", tr("Hex editor")).activated) {
            ImGui::CloseCurrentPopup();
            app.push(makeHexScreen(app, selected_));
        }
        if (ui::row("##backup", tr("Back up now")).activated) {
            ImGui::CloseCurrentPopup();
            // A name is optional; an empty one keeps the time as the label.
            app.promptText({tr("Backup name (optional)"), "", TextKind::Text, 64},
                           [save = selected_, name = entry.info.name](App& app, std::string label) { backUp(app, save, name, label); });
        }
        // Reads every backup record from the SD card.
        if (ImGui::IsWindowAppearing() || backupsRevision_ != app.backups().revision()) {
            backupsRevision_ = app.backups().revision();
            backupCount_ = app.backups().list(titleId_, selected_.slotName()).size();
        }
        if (ui::row("##backups", tr("Backups"), std::to_string(backupCount_)).activated) {
            ImGui::CloseCurrentPopup();
            app.push(makeBackupsScreen(selected_));
        }
        if (ui::row("##reset", tr("Reset save..."), "", ui::color::Danger).activated) {
            ImGui::CloseCurrentPopup();
            confirmReset(app, selected_, entry.info.name);
        }
        if (ui::pressed(ui::Button::B)) ImGui::CloseCurrentPopup();
        ImGui::EndPopup();
    }

    static void openEditor(App& app, const TitleEntry& entry, const st::SaveInfo& save, const st::InstalledEditorInfo& editor) {
        const auto* game = editor.manifest.findGame(entry.info.platform, entry.info.titleId);
        const auto& version = entry.info.displayVersion;
        if (game && !version.empty() && !game->supportsVersion(version)) {
            std::string supported;
            for (const auto& pattern : game->versions) supported += (supported.empty() ? "" : ", ") + pattern;
            app.confirm(tr("Untested game version"), trf("{} supports version {}; this game is {}.", editor.manifest.name, supported, version),
                        tr("Open anyway"), [save, editor](App& app) { app.push(makeEditorScreen(app, save, editor)); });
            return;
        }
        app.push(makeEditorScreen(app, save, editor));
    }

    void chooseSaveFor(App& app, const TitleEntry& entry, const st::InstalledEditorInfo& editor) {
        if (entry.saves.size() == 1) return openEditor(app, entry, entry.saves.front(), editor);
        std::vector<std::pair<std::string, std::function<void(App&)>>> choices;
        for (const auto& save : entry.saves) {
            choices.emplace_back(app.saveLabel(save), [titleId = titleId_, save, editor](App& app) {
                if (const auto* found = app.findTitle(titleId)) openEditor(app, *found, save, editor);
            });
        }
        app.choose(editor.manifest.name, tr("Which save?"), std::move(choices));
    }

    // Empties the save, so the game starts it again from scratch. A backup is taken first.
    static void confirmReset(App& app, const st::SaveInfo& save, const std::string& name) {
        app.confirm(tr("Reset this save?"),
                    trf("Deletes every file in {}; the game starts over. A backup is made first.", app.saveLabel(save)), tr("Reset"),
                    [save, name](App& app) {
                        app.runTask(tr("Resetting"), [&app, save, name](Progress&) -> std::function<void(App&)> {
                            auto mount = app.platform().mount(save);
                            if (!mount) return [error = mount.error()](App& app) { app.showMessage(tr("Cannot open the save"), error); };
                            if ((*mount)->singleFile())
                                return [](App& app) { app.showMessage(tr("Cannot reset"), tr("This save is one file and cannot be emptied.")); };
                            auto record = app.backups().create(**mount, save, name, "before reset", st::BackupKind::Restore);
                            if (!record)
                                return [error = record.error()](App& app) { app.showMessage(tr("Reset cancelled"), error); };
                            try {
                                for (const auto& file : (*mount)->listFiles()) (*mount)->remove(file.path);
                                (*mount)->commit();
                            } catch (const std::exception& error) {
                                return [message = std::string(error.what())](App& app) {
                                    app.showMessage(tr("Reset failed"), message + "\n" + tr("Restore the backup taken before the reset."));
                                };
                            }
                            mount->reset();
                            return [save](App& app) {
                                app.platform().afterRestore(save);
                                app.reloadTitles();
                                app.toast(tr("Save reset"));
                            };
                        });
                    },
                    true);
    }

    static void backUp(App& app, const st::SaveInfo& save, const std::string& name, const std::string& label = {}) {
        app.runTask(tr("Backing up"), [&app, save, name, label](Progress&) -> std::function<void(App&)> {
            auto mount = app.platform().mount(save);
            if (!mount) return [error = mount.error()](App& app) { app.showMessage(tr("Cannot open the save"), error); };
            auto record = app.backups().create(**mount, save, name, "manual", st::BackupKind::Manual, label);
            if (!record) return [error = record.error()](App& app) { app.showMessage(tr("Backup failed"), error); };
            return [size = record->totalSize()](App& app) { app.toast(trf("Backed up {}", ui::formatSize(size))); };
        });
    }

    static void confirmBackUpAll(App& app, const TitleEntry& entry) {
        std::vector<std::pair<st::SaveInfo, std::string>> saves;
        for (const auto& save : entry.saves) saves.emplace_back(save, app.saveLabel(save));
        const auto name = entry.info.name;
        app.confirm(tr("Back up all saves?"), saves.size() == 1 ? tr("1 save") : trf("{} saves", saves.size()), tr("Back up"),
                    [saves, name](App& app) { backUpAll(app, saves, name); });
    }

    static void backUpAll(App& app, std::vector<std::pair<st::SaveInfo, std::string>> saves, std::string name) {
        app.runTask(tr("Backing up"), [&app, saves = std::move(saves), name = std::move(name)](Progress& progress) -> std::function<void(App&)> {
            progress.items = true;
            progress.total = saves.size();
            std::string failures;
            std::size_t done = 0;
            for (const auto& [save, label] : saves) {
                auto mount = app.platform().mount(save);
                std::string error;
                if (!mount) error = mount.error();
                else if (auto record = app.backups().create(**mount, save, name, "manual", st::BackupKind::Manual); !record) error = record.error();
                if (error.empty()) ++done;
                else failures += (failures.empty() ? "" : "\n") + label + ": " + error;
                ++progress.done;
            }
            return [failures, done](App& app) {
                if (failures.empty()) app.toast(done == 1 ? tr("Backed up 1 save") : trf("Backed up {} saves", done));
                else app.showMessage(trf("{} backed up, some failed", done), failures);
            };
        });
    }

    std::string titleId_;
    std::string name_ = tr("Game");
    st::SaveInfo selected_;
    std::string focusedEditor_;
    std::size_t backupCount_ = 0;
    std::uint64_t backupsRevision_ = 0;
};

class BackupsScreen : public Screen {
public:
    explicit BackupsScreen(st::SaveInfo save) : save_(std::move(save)) {}

    std::string title() const override { return tr("Backups"); }
    std::vector<Hint> hints(const App&) const override { return {{"A", tr("Select")}, {"B", tr("Back")}}; }

    void draw(App& app) override {
        if (!recordsRevision_ || *recordsRevision_ != app.backups().revision()) {
            recordsRevision_ = app.backups().revision();
            records_ = app.backups().list(save_.titleId, save_.slotName());
        }
        const auto& records = records_;
        ui::dimText(app.saveLabel(save_) + "  \xC2\xB7  " + save_.titleId);
        if (records.empty()) ui::dimText(tr("No backups yet"));
        for (const auto& record : records) {
            if (ui::row(st::pathToUtf8(record.directory).c_str(), backupLabel(record), ui::formatSize(record.totalSize())).activated) {
                selected_ = record;
                ImGui::OpenPopup("##backupactions");
            }
        }
        // Below the list, so the newest backup has the focus first.
        ImGui::Spacing();
        if (ui::row("##import", tr("Import from a folder..."), "", ui::color::Accent).activated) importSave(app);
        ImGui::SetNextWindowPos(ImGui::GetIO().DisplaySize * 0.5f, ImGuiCond_Appearing, ImVec2(0.5f, 0.5f));
        ImGui::SetNextWindowSize(ImVec2(ImGui::GetFontSize() * 22, 0));
        ImGui::SetNextWindowSizeConstraints(ImVec2(0, 0), ImVec2(ImGui::GetIO().DisplaySize.x * 0.8f, ImGui::GetIO().DisplaySize.y * 0.8f));
        if (ImGui::BeginPopup("##backupactions")) {
            ui::sectionTitle(backupLabel(selected_));
            if (ui::row("##restore", tr("Restore this backup")).activated) {
                ImGui::CloseCurrentPopup();
                auto record = selected_;
                auto save = save_;
                app.confirm(tr("Restore backup?"), trf("Replace the save with the backup from {}?", localTime(record.createdAt)),
                            tr("Restore"), [record, save](App& app) { restore(app, record, save); }, true);
            }
            if (ui::row("##rename", tr("Rename"), selected_.name).activated) {
                ImGui::CloseCurrentPopup();
                app.promptText({tr("Backup name"), selected_.name, TextKind::Text, 64}, [record = selected_](App& app, std::string name) {
                    if (auto renamed = app.backups().rename(record, name); !renamed) app.showMessage(tr("Rename failed"), renamed.error());
                });
            }
            if (ui::row("##export", tr("Export to a folder...")).activated) {
                ImGui::CloseCurrentPopup();
                auto record = selected_;
                pickPath(app, tr("Pick where to export"), FilePick::Folder, defaultBrowseFolder(),
                                         [record](App& app, const std::filesystem::path& folder) {
                                             const auto target = folder / st::pathFromUtf8(record.titleId + "-" + st::pathToUtf8(record.directory.filename()));
                                             auto exported = app.backups().exportTo(record, target);
                                             if (exported) app.toast(trf("Exported to {}", st::pathToUtf8(target)));
                                             else app.showMessage(tr("Export failed"), exported.error());
                                         });
            }
            if (ui::row("##verify", tr("Check integrity")).activated) {
                ImGui::CloseCurrentPopup();
                app.runTask(tr("Checking backup"), [&app, record = selected_](Progress&) -> std::function<void(App&)> {
                    auto verified = app.backups().verify(record);
                    if (!verified) return [error = verified.error()](App& app) { app.showMessage(tr("Backup is damaged"), error); };
                    return [](App& app) { app.toast(tr("Backup is intact")); };
                });
            }
            if (ui::row("##delete", tr("Delete"), "", ui::color::Danger).activated) {
                ImGui::CloseCurrentPopup();
                auto record = selected_;
                app.confirm(tr("Delete backup?"), tr("This cannot be undone."), tr("Delete"), [record](App& app) {
                    if (app.backups().remove(record)) app.toast(tr("Backup deleted"));
                    else app.toast(tr("Could not delete the backup"), true);
                }, true);
            }
            if (ui::pressed(ui::Button::B)) ImGui::CloseCurrentPopup();
            ImGui::EndPopup();
        }
    }

private:
    static void restore(App& app, const st::BackupRecord& record, const st::SaveInfo& save) {
        app.runTask(tr("Restoring"), [&app, record, save](Progress&) -> std::function<void(App&)> {
            auto mount = app.platform().mount(save);
            if (!mount) return [error = mount.error()](App& app) { app.showMessage(tr("Cannot open the save"), error); };
            if (auto safety = app.backups().create(**mount, save, record.titleName, "before restore", st::BackupKind::Restore); !safety)
                return [error = safety.error()](App& app) {
                    app.showMessage(tr("Restore cancelled"), trf("Could not back up the current save: {}", error));
                };
            auto restored = app.backups().restore(record, **mount);
            mount->reset();
            if (!restored) return [error = restored.error()](App& app) { app.showMessage(tr("Restore failed"), error); };
            return [save](App& app) {
                app.platform().afterRestore(save);
                app.toast(tr("Backup restored"));
            };
        });
    }

    void importSave(App& app) {
        auto save = save_;
        pickPath(app, tr("Pick the save folder"), FilePick::Folder, defaultBrowseFolder(), [save](App& app, const std::filesystem::path& folder) {
            app.confirm(tr("Import this save?"), trf("Replace the save with the files in {}?", st::pathToUtf8(folder)), tr("Import"),
                        [save, folder](App& app) { importFolder(app, save, folder); }, true);
        });
    }

    static void importFolder(App& app, const st::SaveInfo& save, const std::filesystem::path& folder) {
        const auto* title = app.findTitle(save.titleId);
        const std::string name = title ? title->info.name : save.titleId;
        app.runTask(tr("Importing"), [&app, save, folder, name](Progress&) -> std::function<void(App&)> {
            auto mount = app.platform().mount(save);
            if (!mount) return [error = mount.error()](App& app) { app.showMessage(tr("Cannot open the save"), error); };
            if (auto safety = app.backups().create(**mount, save, name, "before import", st::BackupKind::Import); !safety)
                return [error = safety.error()](App& app) {
                    app.showMessage(tr("Import cancelled"), trf("Could not back up the current save: {}", error));
                };
            auto imported = app.backups().importFolder(folder, **mount);
            mount->reset();
            if (!imported) return [error = imported.error()](App& app) { app.showMessage(tr("Import failed"), error); };
            return [save](App& app) {
                app.platform().afterRestore(save);
                app.reloadTitles();
                app.toast(tr("Save imported"));
            };
        });
    }

    st::SaveInfo save_;
    std::vector<st::BackupRecord> records_;
    std::optional<std::uint64_t> recordsRevision_;
    st::BackupRecord selected_;
};

}

std::unique_ptr<Screen> makeGameScreen(const std::string& titleId) {
    return std::make_unique<GameScreen>(titleId);
}

std::unique_ptr<Screen> makeBackupsScreen(const st::SaveInfo& save) {
    return std::make_unique<BackupsScreen>(save);
}

}
