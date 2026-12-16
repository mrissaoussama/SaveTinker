#include <functional>
#include <imgui.h>
#include <memory>

#include "app.hpp"
#include "gpu.hpp"
#include "i18n.hpp"
#include "qr_scanner.hpp"
#include "system.hpp"
#include "ui.hpp"

namespace app {

namespace {

class QrScreen : public Screen {
public:
    QrScreen(std::string prompt, std::function<void(App&, std::string)> onFound)
        : prompt_(std::move(prompt)), onFound_(std::move(onFound)) {}

    ~QrScreen() override {
        if (texture_.id) gpu::destroy(texture_.id);
    }

    std::string title() const override { return tr("Scan QR code"); }
    std::vector<Hint> hints(const App&) const override { return {{"B", tr("Back")}}; }

    void draw(App& app) override {
        if (!scanner_) scanner_ = app.system().openQrScanner();
        if (!scanner_) {
            ui::emptyState(tr("No camera on this console"));
            return;
        }
        if (auto text = scanner_->found()) {
            // pop() destroys this screen: keep what the callback needs first.
            auto onFound = std::move(onFound_);
            scanner_.reset();
            app.pop();
            onFound(app, std::move(*text));
            return;
        }
        if (const auto error = scanner_->error(); !error.empty()) {
            ui::wrappedText(error, ui::color::Danger);
            return;
        }
        int width = 0, height = 0;
        if (scanner_->preview(pixels_, width, height, serial_)) {
            if (texture_.id) gpu::destroy(texture_.id);
            texture_ = gpu::upload(pixels_.data(), width, height);
            aspect_ = static_cast<float>(width) / static_cast<float>(height);
        }
        ui::dimText(prompt_);
        if (!texture_.id) {
            ui::dimText(tr("Starting the camera..."));
            return;
        }
        const ImVec2 room = ImGui::GetContentRegionAvail();
        ImVec2 size(room.x, room.x / aspect_);
        if (size.y > room.y) size = ImVec2(room.y * aspect_, room.y);
        ImGui::SetCursorPosX(ImGui::GetCursorPosX() + (room.x - size.x) * 0.5f);
        ImGui::Image(ImTextureRef(static_cast<ImTextureID>(texture_.id)), size, ImVec2(0, 0), ImVec2(texture_.uMax, texture_.vMax));
    }

private:
    std::string prompt_;
    std::function<void(App&, std::string)> onFound_;
    std::unique_ptr<QrScanner> scanner_;
    std::vector<std::uint8_t> pixels_;
    unsigned serial_ = 0;
    gpu::UploadedTexture texture_;
    float aspect_ = 1.0f;
};

}

std::unique_ptr<Screen> makeQrScreen(std::string prompt, std::function<void(App&, std::string)> onFound) {
    return std::make_unique<QrScreen>(std::move(prompt), std::move(onFound));
}

}
