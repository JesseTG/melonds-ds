/*
    Copyright 2023 Jesse Talavera-Greenberg

    melonDS DS is free software: you can redistribute it and/or modify it under
    the terms of the GNU General Public License as published by the Free
    Software Foundation, either version 3 of the License, or (at your option)
    any later version.

    melonDS DS is distributed in the hope that it will be useful, but WITHOUT ANY
    WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS
    FOR A PARTICULAR PURPOSE. See the GNU General Public License for more details.

    You should have received a copy of the GNU General Public License along
    with melonDS DS. If not, see http://www.gnu.org/licenses/.
*/

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>

#include "camera.hpp"
#include "libretro.hpp"
#include "tracy.hpp"

constexpr unsigned DSI_CAMERA_WIDTH = 640;
constexpr unsigned DSI_CAMERA_HEIGHT = 480;
constexpr unsigned START_RETRY_INTERVAL = 15;

/// y1 | (u << 8) | (y2 << 16) | (v << 24)
constexpr size_t DSI_CAMERA_WORDS = DSI_CAMERA_WIDTH * DSI_CAMERA_HEIGHT / 2;

constexpr uint32_t NEUTRAL_YUYV = 0x80408040;
constexpr uint32_t NEUTRAL_XRGB = 0x00404040;

struct Rgb {
    uint32_t r, g, b;
};

constexpr uint32_t Luma(Rgb c) noexcept {
    return (c.r * 19595 + c.g * 38470 + c.b * 7471 + 32768) >> 16;
}

constexpr uint32_t Chroma(int difference, int scale) noexcept {
    return static_cast<uint32_t>(std::clamp((difference * scale + (128 << 16) + 32768) >> 16, 0, 255));
}

constexpr int CB_SCALE = 36984; // 65536 / 1.772
constexpr int CR_SCALE = 46745; // 65536 / 1.402

inline Rgb AverageBlock(const uint8_t* bytes, size_t pitch, unsigned x0, unsigned x1, unsigned y0, unsigned y1) noexcept {
    Rgb sum {0, 0, 0};
    for (unsigned y = y0; y < y1; y++) {
        const uint32_t* row = reinterpret_cast<const uint32_t*>(bytes + static_cast<size_t>(y) * pitch);
        for (unsigned x = x0; x < x1; x++) {
            const uint32_t pixel = row[x]; // XRGB8888
            sum.r += (pixel >> 16) & 0xFF;
            sum.g += (pixel >> 8) & 0xFF;
            sum.b += pixel & 0xFF;
        }
    }

    const uint32_t count = (x1 - x0) * (y1 - y0);
    const uint32_t half = count / 2;
    return {(sum.r + half) / count, (sum.g + half) / count, (sum.b + half) / count};
}

void ConvertToYuyv(const uint32_t* src, unsigned width, unsigned height, size_t pitch, uint32_t* dst) noexcept {
    unsigned cropWidth = width;
    unsigned cropHeight = height;
    if (static_cast<uint64_t>(width) * 3 > static_cast<uint64_t>(height) * 4) {
        cropWidth = std::max(1u, static_cast<unsigned>(static_cast<uint64_t>(height) * 4 / 3));
    }
    else {
        cropHeight = std::max(1u, static_cast<unsigned>(static_cast<uint64_t>(width) * 3 / 4));
    }
    const unsigned cropX = (width - cropWidth) / 2;
    const unsigned cropY = (height - cropHeight) / 2;

    std::array<unsigned, DSI_CAMERA_WIDTH + 1> xEdge {};
    for (unsigned x = 0; x <= DSI_CAMERA_WIDTH; x++) {
        xEdge[x] = cropX + static_cast<unsigned>(static_cast<uint64_t>(x) * cropWidth / DSI_CAMERA_WIDTH);
    }

    const uint8_t* bytes = reinterpret_cast<const uint8_t*>(src);

    for (unsigned dy = 0; dy < DSI_CAMERA_HEIGHT; dy++) {
        const unsigned y0 = cropY + static_cast<unsigned>(static_cast<uint64_t>(dy) * cropHeight / DSI_CAMERA_HEIGHT);
        const unsigned yNext = cropY + static_cast<unsigned>(static_cast<uint64_t>(dy + 1) * cropHeight / DSI_CAMERA_HEIGHT);
        const unsigned y1 = std::max(y0 + 1, yNext); // Always read at least one row
        uint32_t* out = dst + static_cast<size_t>(dy) * (DSI_CAMERA_WIDTH / 2);

        for (unsigned dx = 0; dx < DSI_CAMERA_WIDTH; dx += 2) {
            const Rgb left = AverageBlock(bytes, pitch, xEdge[dx], std::max(xEdge[dx] + 1, xEdge[dx + 1]), y0, y1);
            const Rgb right = AverageBlock(bytes, pitch, xEdge[dx + 1], std::max(xEdge[dx + 1] + 1, xEdge[dx + 2]), y0, y1);

            const uint32_t yLeft = Luma(left);
            const uint32_t yRight = Luma(right);

            const uint32_t u = (
                Chroma(static_cast<int>(left.b) - static_cast<int>(yLeft), CB_SCALE) +
                Chroma(static_cast<int>(right.b) - static_cast<int>(yRight), CB_SCALE) + 1
            ) / 2;
            const uint32_t v = (
                Chroma(static_cast<int>(left.r) - static_cast<int>(yLeft), CR_SCALE) +
                Chroma(static_cast<int>(right.r) - static_cast<int>(yRight), CR_SCALE) + 1
            ) / 2;

            out[dx / 2] = yLeft | (u << 8) | (yRight << 16) | (v << 24);
        }
    }
}

bool MelonDsDs::CameraState::Acquire() noexcept {
    _interface = std::make_optional<retro_camera_callback>();
    _interface->caps = 1 << RETRO_CAMERA_BUFFER_RAW_FRAMEBUFFER;
    _interface->width = DSI_CAMERA_WIDTH;
    _interface->height = DSI_CAMERA_HEIGHT;
    _interface->frame_raw_framebuffer = MelonDsDs::CameraFrameRawFramebuffer;
    _interface->frame_opengl_texture = nullptr;
    _interface->initialized = MelonDsDs::CameraInitialized;
    _interface->deinitialized = MelonDsDs::CameraDeinitialized;

    if (!retro::get_camera_interface(_interface.value()) || _interface->start == nullptr || _interface->stop == nullptr) {
        retro::warn("Camera interface not available.\n");
        _interface = std::nullopt;
        return false;
    }

    _staged.assign(DSI_CAMERA_WORDS, NEUTRAL_YUYV);
    return true;
}

void MelonDsDs::CameraState::Shutdown() noexcept {
    
    if (_interface.has_value() && _hostRunning)
        _interface->stop();
    _selectedCamera = 0;
    _hostRunning = false;
    _hasFrame = false;
    _interface = std::nullopt;
}

void MelonDsDs::CameraState::Start(int num) noexcept {
    if (!_interface.has_value())
        return;

    _selectedCamera |= (1 << num);
    if (_hostRunning)
        return;

    _hostRunning = _interface->start();
    _capturesUntilRetry = START_RETRY_INTERVAL;
    if (!_hostRunning) {
        retro::warn("Couldn't start the host camera; will retry");
    }
}

void MelonDsDs::CameraState::Stop(int num) noexcept {
    _selectedCamera &= ~(1 << num);
    if (!_selectedCamera) {
        if (_interface.has_value() && _hostRunning)
            _interface->stop();
        _hostRunning = false;
        _hasFrame = false;
    }
}

void MelonDsDs::CameraState::CaptureFrame(int num, uint32_t *frame, int width, int height, bool yuv) noexcept {
    ZoneScopedN(TracyFunction);

    if (_interface.has_value() && _selectedCamera && !_hostRunning) {
        if (_capturesUntilRetry > 0) {
            _capturesUntilRetry--;
        }
        else {
            _hostRunning = _interface->start();
            _capturesUntilRetry = START_RETRY_INTERVAL;
            if (_hostRunning) {
                retro::info("Started the host camera after retrying");
            }
        }
    }

    if (!frame || width <= 0 || height <= 0)
        return;

    const size_t words = static_cast<size_t>(width) * static_cast<size_t>(height) / (yuv ? 2 : 1);

    if (yuv && _hasFrame && words == _staged.size()) {
        std::copy(_staged.begin(), _staged.end(), frame);
    }
    else {
        std::fill_n(frame, words, yuv ? NEUTRAL_YUYV : NEUTRAL_XRGB);
    }
}

void MelonDsDs::CameraState::OnFrame(const uint32_t *buffer, unsigned int width, unsigned int height, size_t pitch) noexcept {
    ZoneScopedN(TracyFunction);

    if (!_selectedCamera || _staged.size() != DSI_CAMERA_WORDS)
        return;

    if (!buffer || width == 0 || height == 0 || pitch < static_cast<size_t>(width) * sizeof(uint32_t))
        return;

    ConvertToYuyv(buffer, width, height, pitch, _staged.data());
    _hasFrame = true;
}

void MelonDsDs::CameraState::OnInitialized() noexcept {
}

void MelonDsDs::CameraState::OnDeinitialized() noexcept {
    _hostRunning = false;
    _hasFrame = false;
}

bool MelonDsDs::CameraState::IsInterfaceAvailable() const noexcept {
    return _interface.has_value();
}

bool MelonDsDs::CameraState::IsHostCameraActive() const noexcept {
    return _hostRunning;
}