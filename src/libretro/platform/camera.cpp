/*
    Copyright 2026 Jesse Talavera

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

#include <Platform.h>

#include "../core/core.hpp"
#include "../microphone.hpp"
#include "tracy.hpp"

void melonDS::Platform::Camera_Start(int num, void* userdata) {
    ZoneScopedN(TracyFunction);
    
    MelonDsDs::CoreState& core = *reinterpret_cast<MelonDsDs::CoreState*>(userdata);
    core.GetCameraState().Start(num);
}

void melonDS::Platform::Camera_Stop(int num, void* userdata) {
    ZoneScopedN(TracyFunction);
    
    MelonDsDs::CoreState& core = *reinterpret_cast<MelonDsDs::CoreState*>(userdata);
    core.GetCameraState().Stop(num);
}

void melonDS::Platform::Camera_CaptureFrame(int num, u32 *frame, int width, int height, bool yuv, void* userdata) {
    ZoneScopedN(TracyFunction);
    
    MelonDsDs::CoreState& core = *reinterpret_cast<MelonDsDs::CoreState*>(userdata);
    core.GetCameraState().CaptureFrame(num, frame, width, height, yuv);
}