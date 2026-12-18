#pragma once

#include <imgui.h>
#include <optional>
#include <string>

#include "textures.hpp"

namespace app::ui {

namespace color {
inline constexpr ImU32 Background = IM_COL32(24, 26, 32, 255);
inline constexpr ImU32 Panel = IM_COL32(33, 36, 44, 255);
inline constexpr ImU32 PanelHover = IM_COL32(44, 48, 58, 255);
inline constexpr ImU32 Accent = IM_COL32(0, 190, 210, 255);
inline constexpr ImU32 AccentDim = IM_COL32(0, 120, 135, 255);
inline constexpr ImU32 Text = IM_COL32(236, 238, 242, 255);
inline constexpr ImU32 TextDim = IM_COL32(150, 156, 170, 255);
inline constexpr ImU32 Warning = IM_COL32(245, 190, 70, 255);
inline constexpr ImU32 Danger = IM_COL32(240, 90, 90, 255);
inline constexpr ImU32 Success = IM_COL32(90, 210, 130, 255);
inline constexpr ImU32 Modified = IM_COL32(250, 140, 60, 255);
}

enum class Button { B, X, Y, L, R, ZL, ZR, Plus, Minus, Left, Right };

bool pressed(Button button, bool repeat = false);
// Start on a pad, Ctrl+Q on a keyboard (Ctrl+S, the keyboard's +, writes in the editors).
bool quitPressed();
// A path as the system writes it (backslashes on Windows).
std::string displayPath(std::string path);

// Row height in lines of text; small screens use less than the default 2.3.
void setRowLines(float lines);
float rowHeight();

void focusNextRow();
// True when the row focused last frame takes Left/Right itself (steppers, segmented choices).
bool adjustableFocused();
// For items not drawn with row(): gives the next item a pending focus request, or a restore aimed at `itemId`.
void claimFocus(ImGuiID itemId);
void cancelFocusRequest();
void holdFocusRequests(bool hold);
ImGuiID focusedRow();
void restoreFocus(ImGuiID rowId);

// Rows that react to left/right call this every frame. It returns -1, 0 or 1. Focus is taken from the
// previous frame because a left/right press makes navigation briefly move focus during that frame.
int horizontalInput(ImGuiID rowId, bool focused);
void beginFrame();
bool wasDragged();
void dragScroll();
void wrapNavigation();

struct RowResult {
    ImGuiID id = 0;
    bool activated = false;
    bool focused = false;
    bool hovered = false;
    bool visible = true;  // false when scrolled out of view
};

RowResult row(const char* id, const std::string& label, const std::string& value = {}, ImU32 valueColor = color::TextDim,
              bool selected = false, float height = 0.0f);

RowResult wrappedRow(const char* id, const std::string& label, bool selected, int maxLines);
// `text` when the font can draw all of it, else `fallback` (the 3DS font lacks some symbols).
const char* glyph(const char* text, const char* fallback);

// Draws one line clipped to `width`; with `scroll`, overflowing text pans back and forth.
void drawScrollingText(ImDrawList* draw, const std::string& text, ImVec2 position, float width, float top, float bottom, ImU32 color,
                       bool scroll);

void toggleSwitch(ImVec2 rightEdge, float rowHeight, bool on);
void badge(const std::string& text, ImU32 color);
void sectionTitle(const std::string& text);
void dimText(const std::string& text);
void wrappedText(const std::string& text, ImU32 color = color::Text);
void emptyState(const std::string& title, const std::string& detail = {});
void iconTile(const Texture& texture, const std::string& name, float size);
void qrCode(const std::string& text, float size);
// Scrolls the current window with the right stick (3DS: C-stick).
void scrollWithRightStick();
bool primaryButton(const char* label, float width = 0.0f);
bool dangerButton(const char* label, float width = 0.0f);
void progressBar(float fraction, const std::string& overlay);
std::string formatSize(std::uint64_t bytes);
std::string stepper(const std::string& text);
const char* dropMark();

}
