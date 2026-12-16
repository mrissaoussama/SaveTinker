#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace app {

// Reads QR codes from a camera on its own thread.
class QrScanner {
public:
    virtual ~QrScanner() = default;
    // The text of the first code read, once there is one.
    virtual std::optional<std::string> found() = 0;
    // Copies the newest camera picture (RGBA) if it is newer than `serial`, and updates `serial`.
    virtual bool preview(std::vector<std::uint8_t>& rgba, int& width, int& height, unsigned& serial) = 0;
    // Set when the camera stopped or never started.
    virtual std::string error() = 0;
};

}
