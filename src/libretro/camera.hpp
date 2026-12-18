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

#ifndef MELONDS_DS_CAMERA_HPP
#define MELONDS_DS_CAMERA_HPP

#include <cstdint>
#include <libretro.h>
#include <optional>
#include <vector>

#include "config/types.hpp"
#include "environment.hpp"

namespace MelonDsDs {
    class InputState;
    class CoreConfig;

    class CameraState {
    public:
        bool Acquire() noexcept;
        void Shutdown() noexcept;

        void Start(int num) noexcept;
        void Stop(int num) noexcept;
        void CaptureFrame(int num, uint32_t* frame, int width, int height, bool yuv) noexcept;

        void OnFrame(const uint32_t* buffer, unsigned width, unsigned height, size_t pitch) noexcept;
        void OnInitialized() noexcept;
        void OnDeinitialized() noexcept;

        bool IsInterfaceAvailable() const noexcept;
        bool IsHostCameraActive() const noexcept;

    private:
        std::optional<retro_camera_callback> _interface;
        uint8_t _selectedCamera = 0; // bit 0 = outer, bit 1 = inner
        bool _hostRunning = false;
        bool _hasFrame = false;
        std::vector<uint32_t> _staged;
        unsigned _capturesUntilRetry = 0;
    };
}

#endif //MELONDS_DS_CAMERA_HPP