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

#include "camera.hpp"
#include <optional>

bool MelonDsDs::CameraState::Acquire() noexcept {
    _interface = std::make_optional<retro_camera_callback>();
    _interface->caps = 1 << RETRO_CAMERA_BUFFER_RAW_FRAMEBUFFER;
    _interface->width = 640;
    _interface->height = 480;
    _interface->frame_raw_framebuffer = MelonDsDs::CameraFrameRawFramebuffer;
    _interface->frame_opengl_texture = nullptr;
    _interface->initialized = MelonDsDs::CameraInitialized;
    _interface->deinitialized = MelonDsDs::CameraDeinitialized;

    if (!retro::get_camera_interface(_interface) || _interface->start == nullptr || _interface->stop == nullptr) {
        retro::warn("Camera interface not available.\n");
        return false;
    }

    return true;
}