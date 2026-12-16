#include <3ds.h>
#include <atomic>
#include <format>
#include <memory>
#include <mutex>
#include <thread>

#include "qr_scanner.hpp"
#include "quirc.h"

namespace app {

namespace {

constexpr int kWidth = 400;
constexpr int kHeight = 240;

class CtrQrScanner : public QrScanner {
public:
    explicit CtrQrScanner(s32 priority) {
        thread_ = std::thread([this, priority] {
            svcSetThreadPriority(CUR_THREAD_HANDLE, priority);
            run();
        });
    }

    ~CtrQrScanner() override {
        stop_ = true;
        thread_.join();
    }

    std::optional<std::string> found() override {
        std::lock_guard lock(mutex_);
        return found_;
    }

    bool preview(std::vector<std::uint8_t>& rgba, int& width, int& height, unsigned& serial) override {
        std::lock_guard lock(mutex_);
        if (serial == serial_ || preview_.empty()) return false;
        rgba = preview_;
        width = kWidth;
        height = kHeight;
        serial = serial_;
        return true;
    }

    std::string error() override {
        std::lock_guard lock(mutex_);
        return error_;
    }

private:
    void fail(const std::string& text, Result rc) {
        std::lock_guard lock(mutex_);
        error_ = std::format("{} (0x{:08X})", text, static_cast<std::uint32_t>(rc));
    }

    void run() {
        if (const Result rc = camInit(); R_FAILED(rc)) return fail("The camera cannot be opened", rc);
        quirc* decoder = quirc_new();
        std::vector<std::uint16_t> frame(kWidth * kHeight);
        u32 transfer = 0;
        Result rc = 0;
        if (!decoder || quirc_resize(decoder, kWidth, kHeight) < 0) {
            fail("Out of memory", 0);
        } else if (R_FAILED(rc = CAMU_SetSize(SELECT_OUT1, SIZE_CTR_TOP_LCD, CONTEXT_A)) ||
                   R_FAILED(rc = CAMU_SetOutputFormat(SELECT_OUT1, OUTPUT_RGB_565, CONTEXT_A)) ||
                   R_FAILED(rc = CAMU_SetFrameRate(SELECT_OUT1, FRAME_RATE_15)) ||
                   R_FAILED(rc = CAMU_SetNoiseFilter(SELECT_OUT1, true)) ||
                   R_FAILED(rc = CAMU_SetAutoExposure(SELECT_OUT1, true)) ||
                   R_FAILED(rc = CAMU_SetAutoWhiteBalance(SELECT_OUT1, true)) ||
                   R_FAILED(rc = CAMU_SetTrimming(PORT_CAM1, false)) ||
                   R_FAILED(rc = CAMU_GetMaxBytes(&transfer, kWidth, kHeight)) ||
                   R_FAILED(rc = CAMU_SetTransferBytes(PORT_CAM1, transfer, kWidth, kHeight)) ||
                   R_FAILED(rc = CAMU_Activate(SELECT_OUT1)) || R_FAILED(rc = CAMU_ClearBuffer(PORT_CAM1)) ||
                   R_FAILED(rc = CAMU_StartCapture(PORT_CAM1))) {
            fail("The camera cannot be started", rc);
        } else {
            capture(decoder, frame, transfer);
            CAMU_StopCapture(PORT_CAM1);
        }
        CAMU_Activate(SELECT_NONE);
        camExit();
        if (decoder) quirc_destroy(decoder);
    }

    void capture(quirc* decoder, std::vector<std::uint16_t>& frame, u32 transfer) {
        while (!stop_) {
            Handle received = 0;
            if (const Result rc = CAMU_SetReceiving(&received, frame.data(), PORT_CAM1, kWidth * kHeight * 2, static_cast<s16>(transfer));
                R_FAILED(rc)) {
                return fail("The camera stopped", rc);
            }
            const Result waited = svcWaitSynchronization(received, 300'000'000);
            svcCloseHandle(received);
            if (R_FAILED(waited)) continue;

            std::uint8_t* gray = quirc_begin(decoder, nullptr, nullptr);
            {
                std::lock_guard lock(mutex_);
                preview_.resize(kWidth * kHeight * 4);
                for (int i = 0; i < kWidth * kHeight; ++i) {
                    const std::uint16_t pixel = frame[i];
                    const int r = (pixel >> 11) * 255 / 31;
                    const int g = ((pixel >> 5) & 0x3F) * 255 / 63;
                    const int b = (pixel & 0x1F) * 255 / 31;
                    gray[i] = static_cast<std::uint8_t>((r * 77 + g * 150 + b * 29) >> 8);
                    preview_[i * 4] = static_cast<std::uint8_t>(r);
                    preview_[i * 4 + 1] = static_cast<std::uint8_t>(g);
                    preview_[i * 4 + 2] = static_cast<std::uint8_t>(b);
                    preview_[i * 4 + 3] = 255;
                }
                ++serial_;
            }
            quirc_end(decoder);
            for (int i = 0; i < quirc_count(decoder); ++i) {
                quirc_code code;
                quirc_data data;
                quirc_extract(decoder, i, &code);
                quirc_decode_error_t result = quirc_decode(&code, &data);
                // A code seen in a mirror reads back to front.
                if (result == QUIRC_ERROR_DATA_ECC) {
                    quirc_flip(&code);
                    result = quirc_decode(&code, &data);
                }
                if (result != QUIRC_SUCCESS) continue;
                std::lock_guard lock(mutex_);
                found_ = std::string(reinterpret_cast<const char*>(data.payload), static_cast<std::size_t>(data.payload_len));
                return;
            }
        }
    }

    std::thread thread_;
    std::atomic<bool> stop_{false};
    std::mutex mutex_;
    std::vector<std::uint8_t> preview_;
    unsigned serial_ = 0;
    std::optional<std::string> found_;
    std::string error_;
};

}

std::unique_ptr<QrScanner> openCtrQrScanner(int priority) {
    return std::make_unique<CtrQrScanner>(priority);
}

}
