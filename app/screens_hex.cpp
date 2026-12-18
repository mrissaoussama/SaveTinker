#include <algorithm>
#include <format>
#include <fstream>
#include <ranges>

#include "app.hpp"
#include "i18n.hpp"
#include "save_flow.hpp"
#include "savetinker/checksum.hpp"
#include "savetinker/file_saves.hpp"
#include "ui.hpp"

namespace app {

namespace {

// Bytes per row: 16 where the screen has room, 8 on small ones (3DS top screen, 400 px).
constexpr std::size_t kWideColumns = 16;
constexpr std::size_t kNarrowColumns = 8;

class HexScreen : public Screen {
public:
    HexScreen(App& app, st::SaveInfo save) : target_{std::move(save), {}} {
        const auto* title = app.findTitle(target_.save.titleId);
        target_.titleName = title ? title->info.name : target_.save.titleId;
    }

    std::string title() const override { return tr("Hex editor"); }

    std::vector<Hint> hints(const App&) const override {
        if (!document_) return {{"B", tr("Back")}};
        return {{"A", tr("Edit")}, {"Y", tr("Menu")}, {"X", tr("Find next")}, {"L", tr("Page")}, {"R", tr("Page")},
                {"ZL", tr("Undo")}, {"ZR", tr("Redo")}, {"+", tr("Write")}, {"B", tr("Back")}};
    }

    bool requestClose(App&) override {
        if (document_ && document_->isDirty() && !document_->changesSinceLoad().empty()) {
            reviewing_ = true;
            closing_ = true;
            return false;
        }
        return true;
    }

    void draw(App& app) override {
        if (!error_.empty()) {
            ui::emptyState(tr("Cannot open the save"), error_);
            return;
        }
        if (!document_) {
            ui::emptyState(tr("Loading..."));
            if (!loading_ && !app.busy()) startLoad(app);
            return;
        }
        const auto& buffer = document_->file(file());
        if (!app.modalOpen()) handleInput(app, buffer.size());
        collectMarkedFields(app);

        std::string status = file() + "   " + ui::formatSize(buffer.size());
        if (files_.size() > 1) status += "   " + trf("{} of {}", fileIndex_ + 1, files_.size());
        if (compare_) status += "   " + trf("{} differences from backup", differences_.size());
        // No room for the inspector: the offset and byte at the cursor at least.
        if (!showInspector_ && cursor_ < buffer.size()) status += std::format("   0x{:X} = {}", cursor_, buffer.bytes()[cursor_]);
        ui::dimText(status);

        chooseLayout(buffer.size());
        ImGui::BeginChild("##grid", ImVec2(showInspector_ ? ImGui::GetContentRegionAvail().x - inspectorWidth() : 0, 0),
                          ImGuiChildFlags_None, ImGuiWindowFlags_NoNavInputs);
        drawGrid(buffer);
        ImGui::EndChild();
        if (showInspector_) {
            ImGui::SameLine();
            ImGui::BeginChild("##inspector", ImVec2(0, 0), ImGuiChildFlags_None, ImGuiWindowFlags_NoNavInputs);
            drawInspector(buffer);
            ImGui::EndChild();
        }

        drawMenu(app);
        if (reviewing_) {
            const bool closing = closing_;
            std::function<void()> onDiscard;
            if (closing) onDiscard = [&app] { app.pop(); };
            if (!drawReviewChanges(app, *document_, [this, &app, closing] { write(app, closing); }, {}, onDiscard))
                reviewing_ = closing_ = false;
        }
    }

private:
    void startLoad(App& app) {
        loading_ = true;
        app.runTask(tr("Opening save"), [&app, save = target_.save, self = this, alive = std::weak_ptr<bool>(alive_)](Progress&)
                                            -> std::function<void(App&)> {
            auto loaded = loadSave(app, save);
            std::shared_ptr<st::Document> document;
            std::string error;
            if (loaded) document = std::make_shared<st::Document>(std::move(*loaded));
            else error = loaded.error();
            return [self, alive, document, error](App&) {
                if (alive.expired()) return;
                if (!document) {
                    self->error_ = error;
                    return;
                }
                self->files_ = document->fileNames();
                if (self->files_.empty()) {
                    self->error_ = tr("This save has no files.");
                    return;
                }
                self->document_ = std::make_unique<st::Document>(std::move(*document));
            };
        });
    }

    const std::string& file() const { return files_[fileIndex_]; }

    float inspectorWidth() const { return ImGui::GetFontSize() * 12.5f; }

    float gridWidth(std::size_t columns, bool ascii) const {
        const float charWidth = ImGui::CalcTextSize("0").x;
        const float asciiWidth = ImGui::CalcTextSize("W").x;
        return charWidth * (static_cast<float>(offsetDigits_) + 1 + static_cast<float>(columns) * 3 + 0.6f + (ascii ? 2 : 0)) +
               (ascii ? asciiWidth * static_cast<float>(columns) : 0) + ImGui::GetStyle().ScrollbarSize;
    }

    // Widest layout that fits: 16 columns, then 8; the text column and the inspector go last, inspector first.
    void chooseLayout(std::size_t fileSize) {
        offsetDigits_ = 4;
        while (offsetDigits_ < 16 && (fileSize >> (offsetDigits_ * 4)) != 0) ++offsetDigits_;
        const float room = ImGui::GetContentRegionAvail().x;
        struct Layout {
            std::size_t columns;
            bool ascii;
            bool inspector;
        };
        static constexpr Layout layouts[] = {{kWideColumns, true, true},  {kNarrowColumns, true, true}, {kNarrowColumns, false, true},
                                             {kNarrowColumns, true, false}, {kNarrowColumns, false, false}};
        Layout chosen = layouts[std::size(layouts) - 1];
        for (const auto& layout : layouts) {
            if (gridWidth(layout.columns, layout.ascii) + (layout.inspector ? inspectorWidth() : 0) <= room) {
                chosen = layout;
                break;
            }
        }
        if (chosen.columns != columns_) followCursor_ = true;
        columns_ = chosen.columns;
        showAscii_ = chosen.ascii;
        showInspector_ = chosen.inspector;
    }

    void handleInput(App& app, std::size_t size) {
        if (size == 0) return;
        auto move = [&](std::ptrdiff_t delta) {
            const auto next = static_cast<std::ptrdiff_t>(cursor_) + delta;
            cursor_ = static_cast<std::size_t>(std::clamp<std::ptrdiff_t>(next, 0, static_cast<std::ptrdiff_t>(size) - 1));
            followCursor_ = true;
        };
        auto key = [](ImGuiKey pad, ImGuiKey stick, ImGuiKey arrow) {
            return ImGui::IsKeyPressed(pad, true) || ImGui::IsKeyPressed(stick, true) || ImGui::IsKeyPressed(arrow, true);
        };
        if (key(ImGuiKey_GamepadDpadLeft, ImGuiKey_GamepadLStickLeft, ImGuiKey_LeftArrow)) move(-1);
        if (key(ImGuiKey_GamepadDpadRight, ImGuiKey_GamepadLStickRight, ImGuiKey_RightArrow)) move(1);
        const auto columns = static_cast<std::ptrdiff_t>(columns_);
        if (key(ImGuiKey_GamepadDpadUp, ImGuiKey_GamepadLStickUp, ImGuiKey_UpArrow)) move(-columns);
        if (key(ImGuiKey_GamepadDpadDown, ImGuiKey_GamepadLStickDown, ImGuiKey_DownArrow)) move(columns);
        const auto page = columns * static_cast<std::ptrdiff_t>(visibleRows_);
        if (ui::pressed(ui::Button::L, true) || ImGui::IsKeyPressed(ImGuiKey_PageUp)) move(-page);
        if (ui::pressed(ui::Button::R, true) || ImGui::IsKeyPressed(ImGuiKey_PageDown)) move(page);

        if (ImGui::IsKeyPressed(ImGuiKey_GamepadFaceDown) || ImGui::IsKeyPressed(ImGuiKey_Enter)) editAtCursor(app);
        if (ui::pressed(ui::Button::Y)) ImGui::OpenPopup("##hexmenu");
        if (ui::pressed(ui::Button::X)) findNext(app);
        if (ui::pressed(ui::Button::ZL, true) && document_->undo()) refreshDifferences();
        if (ui::pressed(ui::Button::ZR, true) && document_->redo()) refreshDifferences();
        if (ui::pressed(ui::Button::Plus)) {
            if (document_->changesSinceLoad().empty()) app.toast(tr("No changes to write"));
            else reviewing_ = true;
        }
    }

    void drawGrid(const st::ByteBuffer& buffer) {
        auto* draw = ImGui::GetWindowDrawList();
        const float charWidth = ImGui::CalcTextSize("0").x;
        const float lineHeight = ImGui::GetTextLineHeightWithSpacing() * 1.15f;
        const std::size_t columns = columns_;
        const float offsetWidth = charWidth * static_cast<float>(offsetDigits_ + 1);
        const float byteWidth = charWidth * 3;
        const float asciiWidth = ImGui::CalcTextSize("W").x;
        const std::size_t rows = (buffer.size() + columns - 1) / columns;
        visibleRows_ = std::max<std::size_t>(1, static_cast<std::size_t>(ImGui::GetContentRegionAvail().y / lineHeight) - 1);

        if (followCursor_) {
            const float cursorY = static_cast<float>(cursor_ / columns) * lineHeight;
            const float scroll = ImGui::GetScrollY();
            const float height = ImGui::GetWindowHeight();
            if (cursorY < scroll) ImGui::SetScrollY(cursorY);
            else if (cursorY + lineHeight * 2 > scroll + height) ImGui::SetScrollY(cursorY + lineHeight * 2 - height);
            followCursor_ = false;
        }

        ImGuiListClipper clipper;
        clipper.Begin(static_cast<int>(rows), lineHeight);
        while (clipper.Step()) {
            for (int row = clipper.DisplayStart; row < clipper.DisplayEnd; ++row) {
                const ImVec2 origin = ImGui::GetCursorScreenPos();
                const std::size_t base = static_cast<std::size_t>(row) * columns;
                const auto offsetText = std::format("{:0{}X}", base, offsetDigits_);
                draw->AddText(origin, ui::color::TextDim, offsetText.c_str());
                for (std::size_t column = 0; column < columns && base + column < buffer.size(); ++column) {
                    const std::size_t index = base + column;
                    const auto value = buffer.bytes()[index];
                    const ImVec2 cell(origin.x + offsetWidth + column * byteWidth + (column >= 8 ? charWidth * 0.6f : 0), origin.y);
                    const bool atCursor = index == cursor_;
                    const bool differs = isDifferent(index);
                    const bool marked = markedField(index) != nullptr;
                    if (atCursor) draw->AddRectFilled(ImVec2(cell.x - 2, cell.y - 1), ImVec2(cell.x + charWidth * 2 + 2, cell.y + lineHeight - 3), ui::color::Accent, 3);
                    else if (differs) draw->AddRectFilled(ImVec2(cell.x - 2, cell.y - 1), ImVec2(cell.x + charWidth * 2 + 2, cell.y + lineHeight - 3), IM_COL32(120, 70, 20, 255), 3);
                    else if (marked) draw->AddRectFilled(ImVec2(cell.x - 2, cell.y - 1), ImVec2(cell.x + charWidth * 2 + 2, cell.y + lineHeight - 3), IM_COL32(40, 70, 130, 255), 3);
                    const auto text = std::format("{:02X}", value);
                    const ImU32 tint = atCursor ? IM_COL32(15, 20, 25, 255) : value == 0 ? ui::color::TextDim : ui::color::Text;
                    draw->AddText(cell, tint, text.c_str());

                    if (!showAscii_) continue;
                    const char printable = value >= 0x20 && value < 0x7F ? static_cast<char>(value) : '.';
                    const char glyph[2] = {printable, 0};
                    const ImVec2 asciiCell(origin.x + offsetWidth + columns * byteWidth + charWidth * 2 + column * asciiWidth, origin.y);
                    if (atCursor) draw->AddRectFilled(asciiCell, ImVec2(asciiCell.x + asciiWidth, asciiCell.y + lineHeight - 3), ui::color::AccentDim);
                    const float glyphOffset = (asciiWidth - ImGui::CalcTextSize(glyph).x) * 0.5f;
                    draw->AddText(ImVec2(asciiCell.x + glyphOffset, asciiCell.y), differs ? ui::color::Modified : ui::color::TextDim, glyph);
                }
                ImGui::Dummy(ImVec2(offsetWidth + columns * byteWidth + (showAscii_ ? charWidth * 3 + asciiWidth * columns : 0), lineHeight));
            }
        }
    }

    void drawInspector(const st::ByteBuffer& buffer) {
        ui::sectionTitle(trf("Offset 0x{:X}", cursor_));
        if (const auto* field = markedField(cursor_)) {
            ImGui::PushStyleColor(ImGuiCol_Text, ui::color::Accent);
            ImGui::TextUnformatted((field->label + " (" + field->type + ")").c_str());
            ImGui::PopStyleColor();
        }
        auto line = [&](const char* name, const std::string& value) {
            ImGui::PushStyleColor(ImGuiCol_Text, ui::color::TextDim);
            ImGui::TextUnformatted(name);
            ImGui::PopStyleColor();
            ImGui::SameLine(ImGui::GetFontSize() * 4.2f);
            ImGui::TextUnformatted(value.c_str());
        };
        auto read = [&]<typename T>(st::Endian endian) -> std::string {
            if (cursor_ + sizeof(T) > buffer.size()) return "-";
            return std::to_string(buffer.read<T>(cursor_, endian));
        };
        const auto little = st::Endian::Little;
        line("u8", read.operator()<std::uint8_t>(little));
        line("s8", read.operator()<std::int8_t>(little));
        line("u16", read.operator()<std::uint16_t>(little));
        line("s16", read.operator()<std::int16_t>(little));
        line("u32", read.operator()<std::uint32_t>(little));
        line("s32", read.operator()<std::int32_t>(little));
        line("u64", read.operator()<std::uint64_t>(little));
        line("f32", cursor_ + 4 <= buffer.size() ? std::format("{:.6g}", buffer.readFloat(cursor_)) : "-");
        line("f64", cursor_ + 8 <= buffer.size() ? std::format("{:.6g}", buffer.readDouble(cursor_)) : "-");
        ImGui::Spacing();
        ui::dimText(tr("Big endian"));
        line("u16", read.operator()<std::uint16_t>(st::Endian::Big));
        line("u32", read.operator()<std::uint32_t>(st::Endian::Big));
        ImGui::Spacing();
        line("bits", cursor_ < buffer.size() ? std::format("{:08b}", buffer.bytes()[cursor_]) : "-");
        std::string preview;
        for (std::size_t i = cursor_; i < buffer.size() && i < cursor_ + 16; ++i) {
            const auto value = buffer.bytes()[i];
            preview += value >= 0x20 && value < 0x7F ? static_cast<char>(value) : '.';
        }
        line(trc("text"), preview);
        if (compare_ && cursor_ < compare_->size())
            line(trc("backup"), std::format("{:02X}", (*compare_)[cursor_]));
    }

    void drawMenu(App& app) {
        ImGui::SetNextWindowPos(ImGui::GetIO().DisplaySize * 0.5f, ImGuiCond_Appearing, ImVec2(0.5f, 0.5f));
        ImGui::SetNextWindowSize(ImVec2(ImGui::GetFontSize() * 20, 0));
        ImGui::SetNextWindowSizeConstraints(ImVec2(0, 0), ImVec2(ImGui::GetIO().DisplaySize.x * 0.8f, ImGui::GetIO().DisplaySize.y * 0.8f));
        if (!ImGui::BeginPopup("##hexmenu")) return;
        auto item = [&](const char* id, const std::string& label, const std::string& value = {}) {
            const bool chosen = ui::row(id, label, value).activated;
            if (chosen) ImGui::CloseCurrentPopup();
            return chosen;
        };
        // Old 3DS/2DS have no ZL/ZR.
        if (item("##undo", tr("Undo")) && document_->undo()) refreshDifferences();
        if (item("##redo", tr("Redo")) && document_->redo()) refreshDifferences();
        if (item("##goto", tr("Go to offset"))) {
            app.promptText({tr("Offset (hex)"), std::format("{:X}", cursor_), TextKind::Hex, 16}, [this](App& app, std::string text) {
                try {
                    const auto offset = std::stoull(text, nullptr, 16);
                    if (offset >= document_->file(file()).size()) return app.toast(tr("Past the end of the file"), true);
                    cursor_ = offset;
                    followCursor_ = true;
                } catch (const std::exception&) {
                    app.toast(tr("Not a hex number"), true);
                }
            });
        }
        if (item("##findhex", tr("Find bytes (hex)"))) search(app, true);
        if (item("##findtext", tr("Find text"))) search(app, false);
        if (files_.size() > 1 && item("##nextfile", tr("Next file"), files_[(fileIndex_ + 1) % files_.size()])) {
            fileIndex_ = (fileIndex_ + 1) % files_.size();
            cursor_ = 0;
            compare_.reset();
            differences_.clear();
        }
        if (item("##mark", tr("Mark field here"))) markField(app);
        if (item("##signature", tr("Use as save signature"))) useAsSignature(app);
        const auto* draft = findEditorDraft(app, target_.save.titleId);
        if (item("##draft", tr("Editor creator"), draft ? trf("{} fields", draft->fields.size()) : ""))
            app.push(makeDraftScreen(target_.save.titleId));
        if (item("##compare", tr("Compare with latest backup"))) compareWithBackup(app);
        if (compare_) {
            if (item("##nextdiff", tr("Next difference"))) jumpToDifference(true);
            if (item("##prevdiff", tr("Previous difference"))) jumpToDifference(false);
            if (item("##stopcompare", tr("Stop comparing"))) {
                compare_.reset();
                differences_.clear();
            }
        }
        ImGui::EndPopup();
    }

    void collectMarkedFields(App& app) {
        marked_.clear();
        const auto* draft = findEditorDraft(app, target_.save.titleId);
        if (!draft) return;
        for (const auto& field : draft->fields)
            if (field.file == file()) marked_.push_back(field);
    }

    const st::TemplateField* markedField(std::size_t index) const {
        for (const auto& field : marked_)
            if (index >= field.offset && index < field.offset + st::templateFieldSize(field)) return &field;
        return nullptr;
    }

    void markField(App& app) {
        static const std::vector<st::TemplateField> none;
        const auto* draft = findEditorDraft(app, target_.save.titleId);
        const auto& fields = draft ? draft->fields : none;
        for (std::size_t i = 0; i < fields.size(); ++i) {
            const auto& field = fields[i];
            if (field.file == file() && cursor_ >= field.offset && cursor_ < field.offset + st::templateFieldSize(field))
                return app.push(makeFieldScreen(target_.save.titleId, field, document_->file(file()).bytes(), i));
        }
        st::TemplateField field;
        field.file = file();
        field.offset = cursor_;
        app.push(makeFieldScreen(target_.save.titleId, std::move(field), document_->file(file()).bytes()));
    }

    void useAsSignature(App& app) {
        app.promptText({tr("Signature length in bytes"), "4", TextKind::Number, 3}, [this](App& app, std::string text) {
            std::size_t length = 0;
            try {
                length = std::stoul(text);
            } catch (const std::exception&) {
            }
            const auto& buffer = document_->file(file());
            if (length == 0 || length > 64 || cursor_ + length > buffer.size()) return app.toast(tr("Use 1 to 64 bytes inside the file"), true);
            auto& draft = editorDraft(app, target_.save.titleId);
            draft.detectFile = file();
            draft.magicOffset = cursor_;
            draft.magic = buffer.readBytes(cursor_, length);
            storeEditorDraft(app, target_.save.titleId);
            app.toast(trf("Signature set to {}", st::toHex(draft.magic)));
        });
    }

    void editAtCursor(App& app) {
        const auto& buffer = document_->file(file());
        if (cursor_ >= buffer.size()) return;
        app.promptText({trf("Bytes at 0x{:X} (hex)", cursor_), std::format("{:02X}", buffer.bytes()[cursor_]),
                        TextKind::Hex, 64},
                       [this](App& app, std::string text) {
                           try {
                               const auto bytes = st::fromHex(text);
                               if (bytes.empty()) return;
                               if (cursor_ + bytes.size() > document_->file(file()).size())
                                   return app.toast(tr("Past the end of the file"), true);
                               document_->beginTransaction(trf("Bytes at 0x{:X}", cursor_));
                               document_->write(file(), cursor_, bytes);
                               document_->commitTransaction();
                               cursor_ = std::min(cursor_ + bytes.size(), document_->file(file()).size() - 1);
                               refreshDifferences();
                           } catch (const std::exception&) {
                               app.toast(tr("Use hex digits like 0A FF"), true);
                           }
                       });
    }

    void search(App& app, bool hex) {
        app.promptText({hex ? tr("Find bytes (hex)") : tr("Find text"), lastSearchText_, hex ? TextKind::Hex : TextKind::Text, 128},
                       [this, hex](App& app, std::string text) {
                           try {
                               lastSearch_ = hex ? st::fromHex(text) : st::Bytes(text.begin(), text.end());
                               lastSearchText_ = text;
                           } catch (const std::exception&) {
                               return app.toast(tr("Use hex digits like 0A FF"), true);
                           }
                           findNext(app, true);
                       });
    }

    void findNext(App& app, bool fromCursor = false) {
        if (lastSearch_.empty()) return app.toast(tr("Search first from the menu"), true);
        const auto& buffer = document_->file(file());
        const std::size_t start = fromCursor ? cursor_ : cursor_ + 1;
        auto found = buffer.find(lastSearch_, start);
        if (!found) found = buffer.find(lastSearch_, 0);
        if (!found) return app.toast(tr("Not found"), true);
        cursor_ = *found;
        followCursor_ = true;
    }

    void compareWithBackup(App& app) {
        const auto records = app.backups().list(target_.save.titleId, target_.save.slotName());
        if (records.empty()) return app.toast(tr("No backups yet"), true);
        const auto path = records.front().directory / "files" / st::pathFromUtf8(file());
        const auto view = document_->file(file()).view();
        st::Bytes current(view.begin(), view.end());
        app.runTask(tr("Comparing"), [path, current = std::move(current), name = file(), createdAt = records.front().createdAt, self = this,
                                      alive = std::weak_ptr<bool>(alive_)](Progress&) -> std::function<void(App&)> {
            std::ifstream stream(path, std::ios::binary);
            if (!stream) return [name](App& app) { app.toast(trf("Latest backup has no {}", name), true); };
            auto backup = std::make_shared<st::Bytes>(std::istreambuf_iterator<char>(stream), std::istreambuf_iterator<char>());
            auto differences = std::make_shared<std::vector<st::ByteRange>>(st::diffBytes(current, *backup));
            return [self, alive, backup, differences, name, createdAt](App& app) {
                if (alive.expired() || self->file() != name) return;
                self->compare_ = std::move(*backup);
                self->differences_ = std::move(*differences);
                app.toast(trf("{} differences from {}", self->differences_.size(), createdAt));
            };
        });
    }

    void refreshDifferences() {
        if (!compare_) return;
        differences_ = st::diffBytes(document_->file(file()).view(), *compare_);
    }

    bool isDifferent(std::size_t index) const {
        if (!compare_) return false;
        // In file order.
        const auto after = std::ranges::upper_bound(differences_, index, {}, &st::ByteRange::offset);
        return after != differences_.begin() && index < std::prev(after)->offset + std::prev(after)->length;
    }

    void jumpToDifference(bool forward) {
        if (differences_.empty()) return;
        if (forward) {
            auto next = std::ranges::find_if(differences_, [this](const st::ByteRange& r) { return r.offset > cursor_; });
            cursor_ = next == differences_.end() ? differences_.front().offset : next->offset;
        } else {
            auto previous = std::ranges::find_if(differences_ | std::views::reverse, [this](const st::ByteRange& r) { return r.offset < cursor_; });
            cursor_ = previous == (differences_ | std::views::reverse).end() ? differences_.back().offset : previous->offset;
        }
        followCursor_ = true;
    }

    void write(App& app, bool closeAfter) {
        writeSaveAsync(app, target_, *document_, "before hex edit", [this, closeAfter](App& app) {
            document_->markSaved();
            if (closeAfter) app.pop();
        });
    }

    SaveTarget target_;
    std::unique_ptr<st::Document> document_;
    bool loading_ = false;
    std::shared_ptr<bool> alive_ = std::make_shared<bool>(true);  // finishers check it after the screen may be gone
    std::vector<std::string> files_;
    std::size_t fileIndex_ = 0;
    std::size_t cursor_ = 0;
    std::size_t visibleRows_ = 16;
    std::size_t columns_ = kWideColumns;
    std::size_t offsetDigits_ = 8;
    bool showAscii_ = true;
    bool showInspector_ = true;
    bool followCursor_ = false;
    bool reviewing_ = false;
    bool closing_ = false;
    std::string error_;
    st::Bytes lastSearch_;
    std::string lastSearchText_;
    std::optional<st::Bytes> compare_;
    std::vector<st::ByteRange> differences_;
    std::vector<st::TemplateField> marked_;
};

}

std::unique_ptr<Screen> makeHexScreen(App& app, const st::SaveInfo& save) {
    return std::make_unique<HexScreen>(app, save);
}

}
