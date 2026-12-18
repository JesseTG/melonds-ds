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

#include "core.hpp"

#include <array>
#include <charconv>
#include <DSi.h>

#include <retro_assert.h>

#include <NDS.h>
#include <compat/strl.h>
#include <file/file_path.h>
#include <string/stdstring.h>

#include "console/dsi.hpp"
#include "constants.hpp"
#include "../config/console.hpp"
#include "../exceptions.hpp"
#include "../format.hpp"
#include "../info.hpp"
#include "../microphone.hpp"
#include "../message/error.hpp"
#include "../render/render.hpp"
#include "../retro/task_queue.hpp"
#include "render/software.hpp"

#if defined(HAVE_OPENGL) || defined(HAVE_OPENGLES)
#include "../render/opengl.hpp"
#endif

using std::span;
using namespace melonDS::DSi_NAND;

constexpr size_t DS_MEMORY_SIZE = 0x400000;
constexpr size_t DSI_MEMORY_SIZE = 0x1000000;

/// Where main RAM begins in the ARM9's address space.
constexpr size_t MAIN_RAM_ADDRESS = 0x02000000;

/// Selects the 16MB window that main RAM occupies (0x02000000 to 0x02FFFFFF).
constexpr size_t MAIN_RAM_SELECT = 0xFF000000;

/// Offsets within that window.
/// Main RAM mirrors through whichever of these bits it's too small to use.
constexpr size_t MAIN_RAM_WINDOW_MASK = 0x00FFFFFF;

/// Where the ARM9's ITCM begins; the CP15 fixes it at 0.
constexpr size_t ITCM_ADDRESS = 0x00000000;

/// Selects the 32MB window that ITCM occupies,
/// which is the virtual size that the DS firmware gives it.
/// libnds links ITCM code at 0x01000000 and relies on this.
constexpr size_t ITCM_SELECT = 0xFE000000;

/// The bits of that window that ITCM's 32KB doesn't use,
/// so that the rest of it mirrors them.
constexpr size_t ITCM_DISCONNECT = 0x01FF8000;

/// Where RetroAchievements looks for the ARM9's DTCM, on both the DS and the DSi.
/// See the "Nintendo DS" entry in rcheevos' \c consoleinfo.c.
/// A DSi really does start with its DTCM here,
/// though most games move it somewhere else.
constexpr size_t DTCM_PSEUDO_ADDRESS = 0x0E000000;

static const char* const INTERNAL_ERROR_MESSAGE =
    "An internal error occurred with melonDS DS. "
    "Please contact the developer with the log file.";

static const char* const UNKNOWN_ERROR_MESSAGE =
    "An unknown error has occurred with melonDS DS. "
    "Please contact the developer with the log file.";

date::local_seconds LocalTime() noexcept {
    using namespace std::chrono;

    std::time_t now = system_clock::to_time_t(system_clock::now());
    std::tm tm = *std::localtime(&now);

    year_month_day date {year{tm.tm_year + 1900}, month{tm.tm_mon + 1u}, day{(unsigned)tm.tm_mday}};
    seconds time = hours{tm.tm_hour} + minutes{tm.tm_min} + seconds{tm.tm_sec};

    return static_cast<local_days>(date) + time;
}

MelonDsDs::CoreState::~CoreState() noexcept {
    ZoneScopedN(TracyFunction);
    Console = nullptr;
    melonDS::NDS::Current = nullptr;
}

retro_system_av_info MelonDsDs::CoreState::GetSystemAvInfo() const noexcept {
#ifndef NDEBUG
    if (!_messageScreen) {
        retro_assert(Console != nullptr);
    }
#endif

    retro_system_av_info av {
        .geometry = _screenLayout.Geometry(),
        .timing {
            .fps = FPS,
            .sample_rate = SAMPLE_RATE,
        },
    };

    if (_nudgeMaxHeight) {
        // See UpdateSystemAvInfo
        av.geometry.max_height += 1;
    }

    return av;
}

void MelonDsDs::CoreState::UnloadGame() noexcept {
    // Just in case the frontend forgets to stop the rumbling
    _inputState.StopRumble();
    _cameraState.Shutdown();

    if (!Console) {
        // The console object may be uninitialized
        // if unloading a game after exiting from the error screen.
        return;
    }

    if (Console->IsRunning()) {
        // If the NDS wasn't already stopped due to some internal event...
        Console->Stop();
    }

    UninstallDsiwareIfNeeded();

    Console = nullptr;
    melonDS::NDS::Current = nullptr;
}

const melonDS::NDSHeader* MelonDsDs::CoreState::LoadedHeader() const noexcept {
    if (!_ndsInfo || _ndsInfo->GetData().size() < sizeof(melonDS::NDSHeader))
        return nullptr;

    return reinterpret_cast<const melonDS::NDSHeader*>(_ndsInfo->GetData().data());
}

bool MelonDsDs::CoreState::IsDsiwareSession() const noexcept {
    // Mirrors the condition that installs the title in the first place;
    // see GetDSiArgs in config/console.cpp.
    // These two must stay in lockstep,
    // or a title could be installed and never removed (or vice versa).
    if (!Console || static_cast<ConsoleType>(Console->ConsoleType) != ConsoleType::DSi)
        return false;

    const melonDS::NDSHeader* header = LoadedHeader();

    return header && RequiresNandInstall(*header);
}

void MelonDsDs::CoreState::UninstallDsiwareIfNeeded() noexcept {
    if (!IsDsiwareSession())
        return;

    retro_assert(dynamic_cast<melonDS::DSi*>(Console.get()) != nullptr);

    melonDS::DSi& dsi = *static_cast<melonDS::DSi*>(Console.get());
    retro_assert(dynamic_cast<melonDS::DSi_NAND::NANDImage*>(dsi.SDMMC.GetNAND()) != nullptr);

    UninstallDsiware(dsi.GetNAND());
}

void MelonDsDs::CoreState::Run() noexcept {
    ZoneScopedN(TracyFunction);

    if (_renderState.SoftwareFallbackRequested()) [[unlikely]] {
        // The OpenGL context the frontend gave us turned out to be unusable.
        // This has to come before the deferred initialization below,
        // or StartConsole would try to build melonDS's OpenGL renderer on that same context.
        FallBackToSoftwareRenderer();
    }

    if (_deferredInitializationPending && !RunDeferredInitialization()) [[unlikely]] {
        // If we needed to run any extra setup, but that process failed...
        retro::shutdown();
        return;
    }

    if (_messageScreen) [[unlikely]] {
        RenderErrorScreen();
        return;
    }

    retro_assert(Console != nullptr);
    melonDS::NDS& nds = *Console;

    if (retro::is_variable_updated()) [[unlikely]] {
        // If any settings have changed...
        retro::debug("At least one setting has changed; updating now");
        ParseConfig(Config);
        ApplyConfig(Config);
        UpdateConsole(Config, nds);
    }

    if (!_ndsSramInstalled) [[unlikely]] {
        InstallNdsSram();
        _ndsSramInstalled = true;
    }

    if (_renderState.Ready()) [[likely]] {
        // If the global state needed for rendering is ready...
        UpdateVideoViewsStatus();
        if (_screenLayout.Dirty()) {
            // Recompute layout matrices before reading pointer input so that
            // touch coordinates match the view layout on frame 0 and transition frames.
            ApplyScreenLayout();
        }
        _inputState.Update(Config, _screenLayout);
        _inputState.Apply(nds, _screenLayout, _micState, Config);
        // melonDS pulls microphone samples as it needs them
        // (see Platform::Mic_ReadInput in platform/mic.cpp),
        // so there's nothing to push here.

        if (_screenLayout.Dirty()) {
            // If the active screen layout has changed (either by settings or by hotkey)...
            ApplyScreenLayout();
        }

        if (_syncClock) {
            SetConsoleTime(nds, LocalTime());
        }

        // melonDS's compute renderer throws away all of its shaders whenever its settings change,
        // and it can't emulate a frame until they're compiled again.
        // That takes a few seconds, so a task compiles them a slice at a time
        // while we keep handing the frontend frames; see ShaderCompileTask.
        bool compiling = nds.GetRenderer().NeedsShaderCompile();
        if (compiling && !_shaderCompileTaskId) [[unlikely]] {
            _shaderCompileTaskId = retro::task::push(ShaderCompileTask());
        }

        if (!compiling) [[likely]] {
            // NDS::RunFrame renders the Nintendo DS state to a framebuffer,
            // which is then drawn to the screen by _renderState.Render
            {
                ZoneScopedN("NDS::RunFrame");
                nds.RunFrame();
            }

            // The Rumble Pak was flipped an unknown number of times during that frame;
            // turn those into a single level before anything else can block.
            _inputState.UpdateRumble();
        }
        else {
            // Nothing is driving the Rumble Pak while the console is stopped
            _inputState.StopRumble();
        }

        SendVideoViews();
        _renderState.Render(nds, _inputState, Config, _screenLayout);
        RenderAudio(*Console);

        // Among other things, this is what compiles the shaders
        retro::task::check();

        if (_renderState.SoftwareFallbackRequested()) [[unlikely]] {
            // The OpenGL renderer just proved unusable (most likely while compiling shaders)
            FallBackToSoftwareRenderer();
        }
    }
    else {
        // No frames are running, so nothing is driving the Rumble Pak.
        _inputState.StopRumble();
    }
}

void MelonDsDs::CoreState::Reset() {
    ZoneScopedN(TracyFunction);

    if (_messageScreen) {
        retro::set_error_message("Please follow the advice on this screen, then unload/reload the core.");
        return;
        // TODO: Allow the game to be reset from the error screen
        // (gotta reinitialize the DS here)
    }

    // Flush all data before resetting
    _timeToFirmwareFlush = 0;
    _timeToGbaFlush = 0;
    if (optional<retro::task::TaskHandle> task = retro::task::find(_flushTaskId)) {
        task->Cancel();
    }

    // The OpenGL context isn't guaranteed to be current outside retro_run,
    // so the shader-compiling task mustn't be given a slice by the check() below.
    // Run() starts a new one where this left off; melonDS remembers how far it got.
    CancelShaderCompileTask();

    retro::task::check();
    _savestateSize = std::nullopt;

    retro_assert(Console != nullptr);
    RegisterCoreOptions(Config);
    ParseConfig(Config);
    ApplyConfig(Config);
    _syncClock = Config.StartTimeMode() == StartTimeMode::Sync;

    std::vector<uint8_t> ndsSram(Console->GetNDSSaveLength());
    if (Console->GetNDSSaveLength() && Console->GetNDSSave()) {
        memcpy(ndsSram.data(), Console->GetNDSSave(), Console->GetNDSSaveLength());
    }

    std::vector<uint8_t> gbaSram(Console->GetGBASaveLength());
    if (Console->GetGBASaveLength() && Console->GetGBASave()) {
        memcpy(gbaSram.data(), Console->GetGBASave(), Console->GetGBASaveLength());
    }

    std::vector<melonDS::ARCode> cheats = std::move(Console->AREngine.Cheats);

    // ParseConfig has already run, so this is the console mode we're about to switch *to*.
    // A title that stays on the DSi can stay installed; one that's leaving must be removed now,
    // because by the time we unload it there'll be no NAND to remove it from.
    if (ResolveConsoleType(Config.ConsoleMode(), LoadedHeader()) != ConsoleType::DSi) {
        UninstallDsiwareIfNeeded();
    }

    _cameraState.Shutdown();
    Console = nullptr;
    melonDS::NDS::Current = nullptr;
    Console = CreateConsole(
        *this,
        Config,
        _ndsInfo ? &*_ndsInfo : nullptr,
        _gbaInfo ? &*_gbaInfo : nullptr,
        _gbaSaveInfo ? &*_gbaSaveInfo : nullptr
    );
    retro_assert(Console != nullptr);
    melonDS::NDS::Current = Console.get();
    RegisterMemoryMap(); // The old console's buffers went with it, so refresh the frontend's
    if (Console->ConsoleType == static_cast<int>(ConsoleType::DSi))
        _cameraState.Acquire();
    // TODO: Don't throw out the NDS object (unless changing console type), customize it instead
    if (!ndsSram.empty()) {
        Console->SetNDSSave(ndsSram.data(), ndsSram.size());
    }

    if (!gbaSram.empty()) {
        Console->SetGBASave(gbaSram.data(), gbaSram.size());
    }

    Console->AREngine.Cheats = std::move(cheats);

    _ndsSramInstalled = false;
    InitFlushFirmwareTask();

    // Tell the input system what's in Slot-2 now, if anything;
    // a Rumble Pak that's just been removed has to release the motors.
    _inputState.SetSlot2Input(Console->GetGBACart());
    _inputState.SetConfig(Config);


    StartConsole();
}


void MelonDsDs::CoreState::RenderAudio(melonDS::NDS& nds) noexcept {
    ZoneScopedN(TracyFunction);
    int16_t audio_buffer[0x1000]; // 4096 samples == 2048 stereo frames
    uint32_t size = std::min(nds.SPU.GetOutputSize(), static_cast<int>(sizeof(audio_buffer) / (2 * sizeof(int16_t))));
    // Ensure that we don't overrun the buffer

    size_t read = nds.SPU.ReadOutput(audio_buffer, size);
    retro::audio_sample_batch(audio_buffer, read);
}

bool MelonDsDs::CoreState::RunDeferredInitialization() noexcept {
    ZoneScopedN(TracyFunction);
    retro_assert(Console != nullptr);
    try {
        retro::debug("Starting deferred initialization");
        StartConsole();
        _deferredInitializationPending = false;

        retro::debug("Completed deferred initialization");
    }
    catch (const config_exception& e) {
        retro::error("Deferred initialization failed; displaying error screen");
        retro::error("{}", e.what());
        retro::set_error_message(e.user_message());
        if (!InitErrorScreen(e))
            return false;
    }
    catch (const emulator_exception& e) {
        retro::error("Deferred initialization failed; exiting core");
        retro::error("{}", e.what());
        retro::set_error_message(e.user_message());
        return false;
    }
    catch (const std::exception& e) {
        retro::error("Deferred initialization failed; exiting core");
        retro::set_error_message(e.what());
        return false;
    }
    catch (...) {
        retro::error("Deferred initialization failed; exiting core");
        retro::set_error_message(UNKNOWN_ERROR_MESSAGE);
        return false;
    }

    return true;
}

bool MelonDsDs::CoreState::InitErrorScreen(const config_exception& e) noexcept {
    ZoneScopedN(TracyFunction);
    retro_assert(_messageScreen == nullptr);
    if (getenv("MELONDSDS_SKIP_ERROR_SCREEN")) {
        // This part is for the test suite
        retro::error("Skipping error screen due to the environment variable MELONDSDS_SKIP_ERROR_SCREEN");
        return false;
    }

    retro::task::reset();
    _messageScreen = std::make_unique<error::ErrorScreen>(e);
    Config.SetConfiguredRenderer(RenderMode::Software);
    _renderState.Apply(Config, Console.get());
    _screenLayout.Apply(Config, _renderState);
    _screenLayout.Update();
    retro::error("Error screen initialized");
    return true;
}

void MelonDsDs::CoreState::RenderErrorScreen() noexcept {
    assert(_messageScreen != nullptr);

    if (retro::is_variable_updated()) [[unlikely]] {
        // The error screen follows the same layout settings as the emulated screens,
        // so keep it in step with whatever the player changes while it's shown.
        ParseConfig(Config);
        Config.SetConfiguredRenderer(RenderMode::Software);
        _renderState.Apply(Config, Console.get());
        _screenLayout.Apply(Config, _renderState);
        _inputState.SetConfig(Config);
        _screenLayout.SetDirty();
    }

    UpdateVideoViewsStatus();
    if (_screenLayout.Dirty()) {
        ApplyScreenLayout();
    }

    // The screen layout hotkey works here too, even though there's no console to drive
    _inputState.Update(Config, _screenLayout);
    _inputState.Apply(_screenLayout);

    if (_screenLayout.Dirty()) {
        ApplyScreenLayout();
    }

    SendVideoViews();
    _renderState.Render(*_messageScreen, Config, _screenLayout);
}

void MelonDsDs::CoreState::ApplyScreenLayout() noexcept {
    ZoneScopedN(TracyFunction);
    _screenLayout.Update();

    // The layout never changes the maximum size, so the frontend can keep its video output
    if (!retro::set_geometry(_screenLayout.Geometry())) {
        retro::warn("Failed to update geometry after screen layout change");
    }

    _renderState.RequestRefresh();
}

void MelonDsDs::CoreState::UpdateVideoViewsStatus() noexcept {
    ZoneScopedN(TracyFunction);
    unsigned status = 0;

    if (_viewsStatusSupported) {
        if (optional<unsigned> answer = retro::get_video_views_status()) {
            status = *answer;
        }
        else {
            // A frontend that doesn't know the call won't learn it while content is running
            _viewsStatusSupported = false;
        }
    }

    if (status == _viewsStatus) {
        return;
    }

    retro::info(
        "Video views: presents={} stereo={} headset={}",
        (status & RETRO_VIDEO_VIEWS_STATUS_PRESENTS) != 0,
        (status & RETRO_VIDEO_VIEWS_STATUS_STEREO) != 0,
        (status & RETRO_VIDEO_VIEWS_STATUS_HMD) != 0
    );

    _viewsStatus = status;
    _screenLayout.SetViewsStatus(status);

    // The frontend's stereo modes take over some of the screen options
    _optionVisibility.Update();
}

void MelonDsDs::CoreState::SendVideoViews() noexcept {
    ZoneScopedN(TracyFunction);
    std::span<const retro_video_view> views = _screenLayout.Views();

    if (!views.empty()) {
        // The map goes out with every frame it describes;
        // an unchanged one costs the frontend a comparison,
        // and sending it again covers a frontend that dropped it.
        retro_video_views map {};
        map.views = views.data();
        map.num_views = static_cast<unsigned>(views.size());

        bool accepted = retro::set_video_views(map);
        if (!accepted && !_viewsMapRejected) {
            retro::error("The frontend rejected a video views map of {} views", views.size());
        }

        _viewsMapRejected = !accepted;
        _viewsMapSent = true;
    }
    else if (_viewsMapSent) {
        // This core's own layout applies again, so the frontend should show the frame as it is
        retro_video_views none {};
        retro::set_video_views(none);
        _viewsMapSent = false;
        _viewsMapRejected = false;
    }
}

std::chrono::system_clock::time_point ToSystemTime(std::chrono::local_seconds time) noexcept {
    return std::chrono::system_clock::from_time_t(time.time_since_epoch().count());
}

void MelonDsDs::CoreState::InstallNdsSram() noexcept {
    ZoneScopedN(TracyFunction);

    if (_ndsSramInstalled) return;

    // Apply the save data from the core's SRAM buffer to the cart's SRAM;
    // we need to do this in the first frame of retro_run because
    // retro_get_memory_data is used to copy the loaded SRAM
    // in between retro_load and the first retro_run call.

    // Nintendo DS SRAM is loaded by the frontend
    // and copied into NdsSaveManager via the pointer returned by retro_get_memory.
    // This is where we install the SRAM data into the emulated DS.
    if (_ndsInfo && _ndsSaveManager && _ndsSaveManager->SramLength() > 0) {
        // If we're loading a NDS game that has SRAM...
        ZoneScopedN("NDS::SetNDSSave");
        Console->SetNDSSave(_ndsSaveManager->Sram(), _ndsSaveManager->SramLength());
        retro::debug("Installed {}-byte SRAM", _ndsSaveManager->SramLength());
    }

    _ndsSramInstalled = true;
}

void MelonDsDs::CoreState::SetConsoleTime(melonDS::NDS& nds) noexcept {
    ZoneScopedN(TracyFunction);

    local_seconds now = LocalTime();
    local_seconds targetTime;

    switch (Config.StartTimeMode()) {
        case StartTimeMode::Sync:
        case StartTimeMode::Real: {
            targetTime = now;
            retro::debug("Starting the RTC at {:%F %r} (local time)", ToSystemTime(targetTime));
            break;
        }
        case StartTimeMode::Relative: {
            minutes offset = Config.RelativeDateTimeOffset();
            targetTime = now + offset;
            retro::debug("Starting the RTC at {:%F %r} ({}y, {}, {}, {} from now)",
                ToSystemTime(targetTime),
                Config.RelativeYearOffset().count(),
                Config.RelativeDayOffset(),
                Config.RelativeHourOffset(),
                Config.RelativeMinuteOffset()
            );
            break;
        }
        case StartTimeMode::Absolute: {
            targetTime = Config.AbsoluteStartDateTime();
            retro::debug("Starting the RTC at {:%F %r} (ignoring the local time)", ToSystemTime(targetTime));
            break;
        }
    }

    SetConsoleTime(nds, targetTime);
}

void MelonDsDs::CoreState::SetConsoleTime(melonDS::NDS& nds, local_seconds time) noexcept {
    auto today = year_month_day{floor<days>(time)};
    const auto tpm = floor<seconds>(time);
    const auto dp = floor<days>(tpm);
    auto now = make_time(tpm-dp);
    nds.RTC.SetDateTime(
        static_cast<int>(today.year()),
        static_cast<unsigned>(today.month()),
        static_cast<unsigned>(today.day()),
        now.hours().count(),
        now.minutes().count(),
        now.seconds().count()
    );
}

// When requesting an OpenGL context, we may not get it immediately.
// So we need to wait until we do.
void MelonDsDs::CoreState::StartConsole() {
    ZoneScopedN(TracyFunction);

    retro_assert(Console != nullptr); // This function should only be called if the console is initialized

    retro::debug(TracyFunction);
    _renderState.UpdateRenderer(Config, *Console);

    {
        ZoneScopedN("NDS::Reset");
        Console->Reset();
    }

    SetConsoleTime(*Console);

    if (_ndsInfo) {
        // If we just loaded a game...
        const auto& header = *reinterpret_cast<const melonDS::NDSHeader*>(_ndsInfo->GetData().data());
        bool isDsiMode = Console->ConsoleType == static_cast<int>(ConsoleType::DSi);
        bool isDirectBootConfigured = Config.BootMode() == BootMode::Direct;
        if (isDirectBootConfigured && isDsiMode && RequiresNandInstall(header)) {
            // If we're in DSi mode and this is a DSiWare title on the NAND...
            SetUpDSiWareDirectBoot(*static_cast<melonDS::DSi*>(Console.get()), header);
            // upstream melonDS doesn't support direct boot for DSiWare,
            // but this core does thanks to discoveries by CasualPokePlayer
        }
        else if (Console->GetNDSCart() && (isDirectBootConfigured || Console->NeedsDirectBoot())) {
            // Else if a cart is inserted (even in DSi mode)...
            // Only a title installed onto the NAND skips the cart slot,
            // so anything that's actually in the slot is booted from it --
            // including homebrew that's merely flagged as DSiWare.

            if (const char* ptr = path_basename(_ndsInfo->GetPath().data()); ptr) {
                // If we know the name of the loaded ROM...
                Console->SetupDirectBoot(ptr);
                retro::debug("Initialized direct boot for \"{}\"", ptr);
            }
            else {
                Console->SetupDirectBoot("unknown.nds");
                retro::warn("Initialized direct boot for a ROM with unknown basename, using \"unknown.nds\"");
            }
        }

        // TODO: Handle case where the DSi game exits to the DSi menu
        // (Some can do this, e.g. Flipnote Studio)
    }

    Console->Start();

    retro::info("Started emulated console");
}

void MelonDsDs::CoreState::InitFlushFirmwareTask() noexcept
{
    retro_assert(Console != nullptr);
    string_view firmwareName = Config.FirmwarePath(static_cast<ConsoleType>(Console->ConsoleType));
    if (retro::task::TaskSpec flushTask = FlushFirmwareTask(firmwareName)) {
        _flushTaskId = *retro::task::push(std::move(flushTask));
    }
    else {
        retro::set_error_message("System path not found, changes to firmware settings won't be saved.");
    }
}

void MelonDsDs::CoreState::ResetRenderState() {
    _renderState.ContextReset(*Console, Config);
}

void MelonDsDs::CoreState::DestroyRenderState() {
    _renderState.ContextDestroyed(Console.get());
}

bool MelonDsDs::CoreState::LoadGame(unsigned type, std::span<const retro_game_info> game) noexcept try {
    ZoneScopedN(TracyFunction);

    // The frontend dropped any view map of ours when the last content unloaded,
    // and this object outlives that content.
    _viewsStatus = 0;
    _viewsStatusSupported = true;
    _viewsMapSent = false;
    _viewsMapRejected = false;
    _screenLayout.SetViewsStatus(0);

    InitContent(type, game);

    // ...then load the game.
    if (!retro::set_pixel_format(RETRO_PIXEL_FORMAT_XRGB8888)) {
        throw environment_exception(
            "Failed to set the required XRGB8888 pixel format for rendering; it may not be supported.");
    }

    if (RegisterCoreOptions(Config)) {
        ParseConfig(Config);
        _optionVisibility.Update();
    }
    ApplyConfig(Config);

    _syncClock = Config.StartTimeMode() == StartTimeMode::Sync;
    retro_assert(Console == nullptr);
    // Instantiates the console with games and save data installed
    Console = CreateConsole(
        *this,
        Config,
        _ndsInfo ? &*_ndsInfo : nullptr,
        _gbaInfo ? &*_gbaInfo : nullptr,
        _gbaSaveInfo ? &*_gbaSaveInfo : nullptr
    );

    retro_assert(Console != nullptr);
    melonDS::NDS::Current = Console.get();
    RegisterMemoryMap();
    if (Console->ConsoleType == static_cast<int>(ConsoleType::DSi))
        _cameraState.Acquire();

    if (melonDS::NDSCart::CartCommon* cart = Console->GetNDSCart()) {
        // A title installed onto the NAND isn't inserted into the cart slot,
        // so it can only be in the slot if the player forced DS mode.
        // Homebrew flagged as DSiWare is never installed,
        // so it may legitimately be in the slot in either mode.
        retro_assert(
            !RequiresNandInstall(cart->GetHeader()) ||
            static_cast<ConsoleType>(Console->ConsoleType) == ConsoleType::DS
        );
        InitNdsSave(*cart);
    }

    if (_gbaInfo && _gbaSaveInfo && Console->GetGBASave() && Console->GetGBASaveLength()) {
        // If we inserted a GBA ROM with SRAM...
        _gbaSaveManager = std::make_optional<sram::SaveManager>(Console->GetGBASaveLength());
        retro::task::push(FlushGbaSramTask());
        retro::debug("Initialized and loaded GBA SRAM, and started GBA SRAM flush task.");
    }
    else {
        retro::info("No GBA SRAM was provided.");
    }

    // Let the input system know what's in Slot-2, if anything.
    _inputState.SetSlot2Input(Console->GetGBACart());
    _inputState.SetConfig(Config);

    if (retro::supports_power_status()) {
        retro::task::push(PowerStatusUpdateTask());
    }

    if (optional<unsigned> version = retro::message_interface_version(); version && version >= 1) {
        // If the frontend supports on-screen notifications...
        retro::task::push(OnScreenDisplayTask());
    }

    retro::environment(RETRO_ENVIRONMENT_SET_INPUT_DESCRIPTORS, (void*)&MelonDsDs::input_descriptors);

    InitFlushFirmwareTask();

    if (std::optional<RenderMode> mode = _renderState.GetRenderMode(); mode && UsesOpenGl(*mode)) {
        retro::info("Deferring initialization until the OpenGL context is ready");
        _deferredInitializationPending = true;
    }
    else {
        retro::info("No need to defer initialization, proceeding now");
        StartConsole();
    }

    return true;
}
catch (const config_exception& e) {
    retro::error("{}", e.what());

    return InitErrorScreen(e);
}
catch (const content_exception& e) {
    // Thrown for invalid ROMs
    retro::error("{}", e.what());
    retro::set_error_message(e.what());
    return false;
}
catch (const emulator_exception& e) {
    // Thrown for invalid ROMs
    retro::error("{}", e.what());
    retro::set_error_message(e.user_message());
    return false;
}
catch (const std::exception& e) {
    retro::error("{}", e.what());
    retro::set_error_message(INTERNAL_ERROR_MESSAGE);
    return false;
}
catch (...) {
    retro::set_error_message(UNKNOWN_ERROR_MESSAGE);
    return false;
}

// Reset for the next time
void MelonDsDs::CoreState::UninstallDsiware(melonDS::DSi_NAND::NANDImage& nand) noexcept {
    ZoneScopedN(TracyFunction);

    if (!_ndsInfo) return;

    retro_assert(nand);

    const auto& header = *reinterpret_cast<const melonDS::NDSHeader*>(_ndsInfo->GetData().data());
    retro_assert(RequiresNandInstall(header));

    if (NANDMount mount = NANDMount(nand)) {
        // TODO: Report an error if the title doesn't exist
        // TODO: Only delete the title if the sentinel exists
        ExportDsiwareSaveData(mount, *_ndsInfo, header, TitleData_PublicSav);
        ExportDsiwareSaveData(mount, *_ndsInfo, header, TitleData_PrivateSav);
        ExportDsiwareSaveData(mount, *_ndsInfo, header, TitleData_BannerSav);

        mount.DeleteTitle(header.DSiTitleIDHigh, header.DSiTitleIDLow);
        retro::info("Removed temporarily-installed DSiWare title \"{}\" from NAND image", _ndsInfo->GetPath());
    } else {
        retro::error("Failed to open DSi NAND for uninstallation");
    }
}

void MelonDsDs::CoreState::ExportDsiwareSaveData(NANDMount& nand, const retro::GameInfo& nds_info, const melonDS::NDSHeader& header, int type) noexcept {
    ZoneScopedN(TracyFunction);

    if (type == TitleData_PublicSav && header.DSiPublicSavSize == 0) {
        // If there's no public save data...
        retro::info("Game does not use public save data");
        return;
    }

    if (type == TitleData_PrivateSav && header.DSiPrivateSavSize == 0) {
        // If this game doesn't use private save data...
        retro::info("Game does not use private save data");
        return;
    }

    if (type == TitleData_BannerSav && !(header.AppFlags & 0x4)) {
        // If there's no banner save data...
        retro::info("Game does not use banner save data");
        return;
    }

    char sav_file[PATH_MAX]; // "/path/to/game.zip#game.nds"
    if (!GetDsiwareSaveDataHostPath(sav_file, nds_info, type)) {
        return;
    }

    if (nand.ExportTitleData(header.DSiTitleIDHigh, header.DSiTitleIDLow, type, sav_file)) {
        retro::info("Exported DSiWare save data to \"{}\"", sav_file);
    } else {
        retro::warn("Couldn't export DSiWare save data to \"{}\"", sav_file);
    }
}

void MelonDsDs::CoreState::ApplyConfig(const CoreConfig& config) noexcept {
    ZoneScopedN(TracyFunction);
    MicInputMode oldMicInputMode = config.MicInputMode();

    std::optional<RenderMode> oldRenderer = _renderState.GetRenderMode();
    glm::uvec2 oldMaxSize = _screenLayout.MaxBufferSize();
    _renderState.Apply(config, Console.get());
    _screenLayout.Apply(config, _renderState);
    _inputState.SetConfig(config);
    _micState.SetConfig(config);
    _netState.Apply(config);
    _screenLayout.SetDirty();

    if (oldMicInputMode != MicInputMode::HostMic && config.MicInputMode() == MicInputMode::HostMic) {
        // If we want to use the host's microphone, and we're coming from another setting...
        // (so that excessive warnings aren't shown)
        if (!_micState.IsMicInterfaceAvailable() && config.ShowUnsupportedFeatureWarnings()) {
            // ...but this frontend doesn't support it...
            retro::set_warn_message("This frontend doesn't support microphones.");
        }
        else if (!_micState.IsHostMicOpen()) {
            retro::warn("Failed to open host microphone");
        }
    }

    std::optional<RenderMode> newRenderer = _renderState.GetRenderMode();

    if (oldRenderer && newRenderer) {
        // If this isn't the first time we're setting the renderer...
        if (oldRenderer != newRenderer) {
            // If we're switching renderer modes...
            retro::debug("Switching render mode from {} to {}", *oldRenderer, *newRenderer);
        }

        _renderState.UpdateRenderer(Config, *Console);
        UpdateSystemAvInfo(oldMaxSize);
        _screenLayout.SetDirty();
    }
    else {
        // The frontend will learn about our first context and geometry from retro_get_system_av_info
        (void)_renderState.TakeContextChange();
    }
}

// RetroArch sizes its framebuffer by the larger of the two maximum dimensions,
// so UpdateSystemAvInfo's extra row must never make the height the larger one.
static_assert(MelonDsDs::MaxBufferHeight(1) + 1 < MelonDsDs::MaxBufferWidth(1));

void MelonDsDs::CoreState::UpdateSystemAvInfo(glm::uvec2 oldMaxSize) noexcept {
    ZoneScopedN(TracyFunction);
    bool contextChanged = _renderState.TakeContextChange();
    bool resized = _screenLayout.MaxBufferSize() != oldMaxSize;

    if (!contextChanged && !resized) {
        // Anything else (like a new screen layout) goes through SET_GEOMETRY once Run() updates the layout
        return;
    }

    if (contextChanged && !resized) {
        // We've asked the frontend for a new OpenGL context (or told it we're done with one),
        // but it only acts on that when it rebuilds its video driver,
        // and RetroArch only does *that* when our maximum geometry changes.
        // So we change it by one row, which costs nothing (see the static_assert above).
        _nudgeMaxHeight = !_nudgeMaxHeight;
    }

    retro_system_av_info av = GetSystemAvInfo();
    if (retro::set_system_av_info(av)) {
        retro::info("Updated system AV info (maximum size {}x{})", av.geometry.max_width, av.geometry.max_height);
    }
    else {
        retro::warn("Failed to update system AV info");
    }
}

void MelonDsDs::CoreState::CancelShaderCompileTask() noexcept {
    if (!_shaderCompileTaskId) {
        return;
    }

    if (optional<retro::task::TaskHandle> task = retro::task::find(*_shaderCompileTaskId)) {
        task->Cancel();
    }

    _shaderCompileTaskId = std::nullopt;
}

void MelonDsDs::CoreState::FallBackToSoftwareRenderer() noexcept {
    ZoneScopedN(TracyFunction);
    retro::warn("Falling back to the software renderer");

    // The renderer whose shaders were being compiled is about to be replaced
    CancelShaderCompileTask();

    glm::uvec2 oldMaxSize = _screenLayout.MaxBufferSize();
    std::string message = _renderState.FallBackToSoftware(Config, Console.get());
    _screenLayout.Apply(Config, _renderState);

    // The frontend sized its output for the OpenGL renderer; tell it what we're really producing now
    UpdateSystemAvInfo(oldMaxSize);

    if (Console && !_deferredInitializationPending) {
        // (If initialization is still pending, StartConsole will install the renderer itself)
        _renderState.UpdateRenderer(Config, *Console);
    }

    _screenLayout.SetDirty();

    if (!message.empty()) {
        retro::set_warn_message(message.c_str());
    }
}

void MelonDsDs::CoreState::InitContent(unsigned type, std::span<const retro_game_info> game) {
    ZoneScopedN(TracyFunction);

    // First initialize the content info...
    switch (type) {
        case MELONDSDS_GAME_TYPE_SLOT_1_2_BOOT:
            if (game.size() > 2 && game[2].path != nullptr) {
                // If we got a GBA SRAM file...
                _gbaSaveInfo = game[2];
            }

            [[fallthrough]];
        case MELONDSDS_GAME_TYPE_SLOT_1_2_BOOT_NO_SRAM:
            if (game.size() > 1) {
                // If we got a GBA ROM...
                retro_assert(game[1].data != nullptr);
                _gbaInfo = game[1];
            }

            [[fallthrough]];
        case MELONDSDS_GAME_TYPE_NDS:
            if (!game.empty()) {
                // Not an error if no content was provided,
                // it means we're loading the DS or DSi menu

                const char* extension = path_get_extension(game[0].path);

                if (string_is_equal("sav", extension) || string_is_equal("srm", extension)) {
                    throw content_exception("Loaded a save file instead of a ROM, ensure that you opened the right file.");
                }

                if (game[0].size == 0) {
                    throw content_exception("Loaded an empty file as content, please load a valid Nintendo DS ROM.");
                }

                if (game[0].data == nullptr) {
                    throw content_exception("Failed to load the content data, the frontend may have a bug.");
                }

                _ndsInfo = game[0];
            }
            break;
        default:
            retro::error("Unknown game type {}", type);
            retro::set_error_message(INTERNAL_ERROR_MESSAGE);
            throw std::runtime_error("Unknown game type");
    }
}

bool MelonDsDs::CoreState::UpdateOptionVisibility() noexcept {
    return _optionVisibility.Update();
}

/// Savestates in melonDS can vary in size depending on the game,
/// so we have to try saving the state first before we can know how big it'll be.
/// RetroArch may try to call this function before the ROM is installed
/// if rewind mode is enabled
size_t MelonDsDs::CoreState::SerializeSize() const noexcept {
    ZoneScopedN(TracyFunction);
    if (_messageScreen)
        return 0;
    // If there's an error, there's nothing to serialize

    if (!_savestateSize.has_value()) {
        // If we haven't yet figured out how big the savestate should be...

        retro_assert(Console != nullptr);
        if (static_cast<ConsoleType>(Console->ConsoleType) == ConsoleType::DSi) {
            // DSi mode doesn't support savestates right now
            _savestateSize = 0;
            // TODO: When DSi mode supports savestates, remove this conditional block
        }
        else {
#ifndef NDEBUG
            if (_ndsInfo) {
                // If we're booting with a ROM...

                // Savestate size varies by several factors, but SRAM length is the big one.
                // We won't know the size of the cart's SRAM until it's loaded,
                // so we can't know the savestate size until then.
                // We must ensure the cart is loaded before the frontend starts to ask about the savestate size!
                retro_assert(Console->NDSCartSlot.GetCart() != nullptr);
            }
#endif

            melonDS::Savestate state;
            Console->DoSavestate(&state);
            size_t length = state.Length();
            _savestateSize = length;

            retro::info(
                "Savestate requires {}B = {}KiB = {}MiB (before compression)",
                length,
                length / 1024.0f,
                length / 1024.0f / 1024.0f
            );
        }
    }

    retro_assert(_savestateSize.has_value());

    return *_savestateSize;
}

bool MelonDsDs::CoreState::Serialize(std::span<std::byte> data) const noexcept {
    ZoneScopedN(TracyFunction);
    if (_messageScreen)
        return false;

    retro_assert(Console != nullptr);

#ifndef NDEBUG
    if (_ndsInfo) {
        // If we're booting with a ROM...
        retro_assert(Console->GetNDSCart() != nullptr);
    }
#endif
    if (static_cast<ConsoleType>(Console->ConsoleType) == ConsoleType::DSi) {
        // DSi mode doesn't support savestates right now
        retro::error("DSi mode does not support saving states");
        return false;
    }

    if (_savestateSize) {
        // If we know how big the savestate for this game should be...
        melonDS::Savestate state(data.data(), data.size(), true);

        return Console->DoSavestate(&state) && !state.Error;
    }

    melonDS::Savestate state;
    Console->DoSavestate(&state);
    size_t length = state.Length();
    _savestateSize = length;

    if (_savestateSize != data.size()) {
        retro::error("Expected to save a {}-byte savestate, got a {}-byte buffer", *_savestateSize, data.size());
        return false;
    }

    memcpy(data.data(), state.Buffer(), state.Length());
    return true;
}

bool MelonDsDs::CoreState::Unserialize(std::span<const std::byte> data) noexcept {
    ZoneScopedN(TracyFunction);
    if (_messageScreen)
        return false;

    retro_assert(Console != nullptr);

#ifndef NDEBUG
    if (_ndsInfo.has_value()) {
        // If we're booting with a ROM...
        retro_assert(Console->GetNDSCart() != nullptr);
    }
#endif

    if (static_cast<ConsoleType>(Console->ConsoleType) == ConsoleType::DSi) {
        // DSi mode doesn't support savestates right now
        retro::error("DSi mode does not support loading states");
        return false;
    }

    if (!_savestateSize) {
        // If the frontend hasn't asked us about the savestate size yet...
        _savestateSize = SerializeSize();
    }

    if (data.size() != _savestateSize) {
        retro::error("Expected to load a {}-byte savestate, got {} bytes", *_savestateSize, data.size());
        return false;
    }

    melonDS::Savestate savestate(const_cast<void*>(static_cast<const void*>(data.data())), data.size(), false);

    if (savestate.Error) {
        uint16_t major = savestate.MajorVersion();
        uint16_t minor = savestate.MinorVersion();
        retro::error("Expected a savestate of major version {}, got {}.{}", SAVESTATE_MAJOR, major, minor);

        if (major < SAVESTATE_MAJOR) {
            // If this savestate is too old...
            retro::set_error_message(
                "This savestate is too old, can't load it.\n"
                "Save your game normally in the older version and import the save data.");
        }
        else if (major > SAVESTATE_MAJOR) {
            // If this savestate is too new...
            retro::set_error_message(
                "This savestate is too new, can't load it.\n"
                "Save your game normally in the newer version, "
                "then update this core or import the save data.");
        }

        return false;
    }

    if (data.size() != *_savestateSize) {
        retro::error("Expected a {}-byte savestate, got one of {} bytes", *_savestateSize, data.size());
        retro::set_error_message("Can't load this savestate, most likely the ROM or the core is wrong.");
        return false;
    }

    if (!(Console->DoSavestate(&savestate) && !savestate.Error))
        return false;

    // The loaded state's Rumble Pak register may differ from the one we just left,
    // but melonDS won't report that as a flip;
    // drop the buffered activity so the new timeline starts quiet.
    _inputState.StopRumble();

    return true;
}

void MelonDsDs::CoreState::RegisterMemoryMap() const noexcept {
    ZoneScopedN(TracyFunction);
    retro_assert(Console != nullptr);

    // A DS's 4MB repeats four times across the 16MB window at 0x02000000,
    // while a DSi's 16MB fills it exactly;
    // disconnecting the window bits that the RAM doesn't need declares those mirrors.
    // NDS::MainRAMMask would say the same thing,
    // except that a DSi changes it at runtime as the firmware unlocks the extra 12MB.
    size_t mainRamSize = GetMemorySize(RETRO_MEMORY_SYSTEM_RAM);
    retro_assert(mainRamSize != 0);

    std::array<retro_memory_descriptor, 3> descriptors = {};

    retro_memory_descriptor& mainRam = descriptors[0];
    mainRam.flags = RETRO_MEMDESC_SYSTEM_RAM;
    mainRam.ptr = Console->MainRAM;
    mainRam.start = MAIN_RAM_ADDRESS;
    mainRam.select = MAIN_RAM_SELECT;
    mainRam.disconnect = MAIN_RAM_WINDOW_MASK & ~(mainRamSize - 1);
    mainRam.len = mainRamSize;
    mainRam.addrspace = nullptr;

    retro_memory_descriptor& itcm = descriptors[1];
    itcm.flags = RETRO_MEMDESC_SYSTEM_RAM;
    itcm.ptr = Console->ARM9.ITCM;
    itcm.start = ITCM_ADDRESS;
    itcm.select = ITCM_SELECT;
    itcm.disconnect = ITCM_DISCONNECT;
    itcm.len = melonDS::ITCMPhysicalSize;
    itcm.addrspace = nullptr;

    // DTCM is moveable, so it has no fixed address to describe;
    // the ARM9 puts it at 0x027C0000 on a retail DS and wherever the game asks otherwise.
    // Reads at its real address hit the main RAM mirror that surrounds it instead,
    // because main RAM comes first in this map.
    retro_memory_descriptor& dtcm = descriptors[2];
    dtcm.flags = RETRO_MEMDESC_SYSTEM_RAM;
    dtcm.ptr = Console->ARM9.DTCM;
    dtcm.start = DTCM_PSEUDO_ADDRESS;
    dtcm.select = 0;
    dtcm.disconnect = 0;
    dtcm.len = melonDS::DTCMPhysicalSize;
    dtcm.addrspace = nullptr;

    std::span<const retro_memory_descriptor> memoryMap(descriptors.data(), descriptors.size());
    if (!retro::set_memory_maps(memoryMap)) {
        // Not fatal; the frontend can still reach main RAM through retro_get_memory_data.
        retro::warn("Frontend refused the memory map; cheats and achievements may not work.");
    }
}

std::byte* MelonDsDs::CoreState::GetMemoryData(unsigned id) noexcept {
    ZoneScopedN(TracyFunction);
    if (_messageScreen)
        return nullptr;

    switch (id) {
        case RETRO_MEMORY_SYSTEM_RAM:
            retro_assert(Console != nullptr);
            return reinterpret_cast<std::byte*>(Console->MainRAM);
        case RETRO_MEMORY_SAVE_RAM:
            return _ndsSaveManager ? reinterpret_cast<std::byte*>(_ndsSaveManager->Sram()) : nullptr;
        default:
            return nullptr;
    }
}

size_t MelonDsDs::CoreState::GetMemorySize(unsigned id) const noexcept {
    if (_messageScreen)
        return 0;

    switch (id) {
        case RETRO_MEMORY_SYSTEM_RAM: {
            retro_assert(Console != nullptr);
            switch (auto consoleType = static_cast<ConsoleType>(Console->ConsoleType)) {
                default:
                    retro::warn("Unknown console type {}, returning memory size of 4MB.", consoleType);
                    [[fallthrough]];
                // Intentional fall-through
                case ConsoleType::DS:
                    return DS_MEMORY_SIZE; // 4MB, the size of the DS system RAM
                case ConsoleType::DSi:
                    return melonDS::MainRAMMaxSize; // 16MB, the size of the DSi system RAM
            }
        }
        case RETRO_MEMORY_SAVE_RAM:
            return _ndsSaveManager ? _ndsSaveManager->SramLength() : 0;
        default:
            return 0;
    }
}

void MelonDsDs::CoreState::CheatReset() noexcept
{
    ZoneScopedN(TracyFunction);
    retro::debug("retro_cheat_reset()\n");

    if (Console)
    {
        Console->AREngine.Cheats.clear();
    }
}

void MelonDsDs::CoreState::CheatSet(unsigned index, bool enabled, std::string_view code) noexcept {
    ZoneScopedN(TracyFunction);
    retro::debug("retro_cheat_set({}, {}, {})\n", index, enabled, code);
    if (code.empty())
        return;

    if (!Console)
        return;

    if (!regex_match(code.cbegin(), code.cend(), _cheatSyntax)) {
        // If we're trying to activate this cheat code, but it's not valid...
        retro::set_warn_message("Cheat #{} ({:.8}...) isn't valid, ignoring it.", index, code);
        return;
    }

    melonDS::ARCode curcode {
        .Name = string(code),
        .Enabled = enabled,
        .Code = {}
    };

    // NDS cheats are sequence of unsigned 32-bit integers, each of which is hex-encoded
    auto end = std::cregex_iterator();
    for (auto i = std::cregex_iterator(code.cbegin(), code.cend(), _tokenSyntax); i != end; ++i) {
        const std::csub_match& match = (*i)[0];
        retro_assert(match.matched);
        uint32_t token = 0;
        std::from_chars_result result = std::from_chars(match.first, match.second, token, 16);
        retro_assert(result.ec == std::errc());
        curcode.Code.push_back(token);
    }

    if (index < Console->AREngine.Cheats.size())
    { // If we're updating the state of a cheat that already exists...
        Console->AREngine.Cheats[index] = std::move(curcode);
    }
    else
    { // If we're adding a new cheat...
        Console->AREngine.Cheats.push_back(std::move(curcode));
    }
}
