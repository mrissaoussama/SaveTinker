#pragma once

// Buttons on the 3DS bottom screen. They stand in for the shoulder buttons and C-stick that the Old 3DS and
// 2DS lack, and are pressed like the real ones.

#include <3ds.h>
#include <imgui.h>
#include <span>
#include <string>

#include "i18n.hpp"

namespace app::touch_panel {

constexpr float kWidth = 320.0f;
constexpr float kHeight = 240.0f;

struct Button {
    float x, y, w, h;
    u32 key;
    const char* label;
    const char* hint;
};

// Four columns of 68 px, and a strip on the right for scrolling.
inline std::span<const Button> buttons() {
    static constexpr Button layout[] = {
        {4, 4, 64, 72, KEY_L, "L", nullptr},
        {72, 4, 64, 72, KEY_ZL, "ZL", "Undo"},
        {140, 4, 64, 72, KEY_ZR, "ZR", "Redo"},
        {208, 4, 64, 72, KEY_R, "R", nullptr},
        {4, 84, 64, 72, KEY_Y, "Y", nullptr},
        {72, 84, 64, 72, KEY_X, "X", nullptr},
        {140, 84, 64, 72, KEY_SELECT, "-", nullptr},
        {208, 84, 64, 72, KEY_START, "+", nullptr},
        {4, 164, 132, 72, KEY_B, "B", nullptr},
        {140, 164, 132, 72, KEY_A, "A", nullptr},
        {276, 4, 40, 114, KEY_CSTICK_UP, "^", nullptr},
        {276, 122, 40, 114, KEY_CSTICK_DOWN, "v", nullptr},
    };
    return layout;
}

// Keys under the stylus, as hidKeysHeld() bits.
inline u32 heldKeys() {
    if (!(hidKeysHeld() & KEY_TOUCH)) return 0;
    touchPosition touch{};
    hidTouchRead(&touch);
    for (const auto& button : buttons())
        if (touch.px >= button.x && touch.px < button.x + button.w && touch.py >= button.y && touch.py < button.y + button.h)
            return button.key;
    return 0;
}

// Fills `list` for a 320x240 target. Call between NewFrame and Render, so the font is ready.
inline void draw(ImDrawList& list, u32 held) {
    list._ResetForNewFrame();
    list.PushClipRect({0, 0}, {kWidth, kHeight});
    list.PushTexture(ImGui::GetIO().Fonts->TexRef);
    const ImGuiStyle& style = ImGui::GetStyle();
    ImFont* font = ImGui::GetFont();
    // Fixed: the buttons are sized for fingers, not by the interface size setting.
    constexpr float size = 12.0f;
    for (const auto& button : buttons()) {
        const ImVec2 min{button.x, button.y}, max{button.x + button.w, button.y + button.h};
        const ImVec4 color = style.Colors[(held & button.key) ? ImGuiCol_ButtonActive : ImGuiCol_Button];
        list.AddRectFilled(min, max, ImGui::ColorConvertFloat4ToU32(color), 6.0f);
        const ImU32 text = ImGui::GetColorU32(ImGuiCol_Text);
        const ImVec2 labelSize = font->CalcTextSizeA(size * 1.4f, kWidth, 0.0f, button.label);
        float top = button.y + (button.h - labelSize.y) / 2;
        std::string hint;
        if (button.hint) {
            hint = tr(button.hint);
            top -= size / 2;
        }
        list.AddText(font, size * 1.4f, {button.x + (button.w - labelSize.x) / 2, top}, text, button.label);
        if (!hint.empty()) {
            const ImVec2 hintSize = font->CalcTextSizeA(size, kWidth, 0.0f, hint.c_str());
            list.AddText(font, size, {button.x + (button.w - hintSize.x) / 2, top + labelSize.y}, text, hint.c_str());
        }
    }
    list.PopTexture();
    list.PopClipRect();
}

}
