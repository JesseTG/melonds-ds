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

#ifndef MELONDS_DS_ENVIRONMENT_HPP
#define MELONDS_DS_ENVIRONMENT_HPP

#include <optional>
#include <string>
#include <string_view>
#include <libretro.h>
#include <glm/ext/vector_int2_sized.hpp>
#undef isnan
#include <fmt/format.h>
#include "std/chrono.hpp"
#include "std/span.hpp"

namespace retro {
    constexpr unsigned DEFAULT_ERROR_DURATION = 5000; // in ms
    constexpr unsigned DEFAULT_ERROR_PRIORITY = 3;

    enum class ScreenOrientation {
        Normal = 0,
        RotatedLeft = 1,
        UpsideDown = 2,
        RotatedRight = 3,
    };

    /// For use by other parts of the core
    bool environment(unsigned cmd, void *data) noexcept;

    bool set_pixel_format(retro_pixel_format format) noexcept;
    bool set_screen_rotation(ScreenOrientation orientation) noexcept;
    bool set_core_options(const retro_core_options_v2& options) noexcept;

    [[nodiscard]] bool is_variable_updated() noexcept;

    void fmt_log(retro_log_level level, fmt::string_view fmt, fmt::format_args args) noexcept;

    template <typename... T>
    void debug(fmt::format_string<T...> format, T&&... args) noexcept {
        fmt_log(RETRO_LOG_DEBUG, format.get(), fmt::make_format_args(args...));
    }

    template <typename... T>
    void info(fmt::format_string<T...> format, T&&... args) noexcept {
        fmt_log(RETRO_LOG_INFO, format.get(), fmt::make_format_args(args...));
    }

    template <typename... T>
    void warn(fmt::format_string<T...> format, T&&... args) noexcept {
        fmt_log(RETRO_LOG_WARN, format.get(), fmt::make_format_args(args...));
    }

    template <typename... T>
    void error(fmt::format_string<T...> format, T&&... args) noexcept {
        fmt_log(RETRO_LOG_ERROR, format.get(), fmt::make_format_args(args...));
    }

    [[gnu::format(printf, 2, 0)]]
    [[gnu::access(read_only, 2)]]
    void vlog(enum retro_log_level level, const char* fmt, va_list va) noexcept;
    std::optional<unsigned> message_interface_version() noexcept;
    bool set_message(const struct retro_message_ext &message);
    [[gnu::access(read_only, 1)]]
    bool set_error_message(const char* message, unsigned duration);
    bool set_error_message(const char* message);
    bool fmt_message(retro_log_level level, fmt::string_view format, fmt::format_args args) noexcept;

    template <typename... T>
    bool set_error_message(fmt::format_string<T...> format, T&&... args) noexcept {
        return fmt_message(RETRO_LOG_ERROR, format, fmt::make_format_args(args...));
    }

    template <typename... T>
    bool set_warn_message(fmt::format_string<T...> format, T&&... args) noexcept {
        return fmt_message(RETRO_LOG_WARN, format, fmt::make_format_args(args...));
    }

    bool set_warn_message(const char* message);
    bool set_warn_message(const char* message, unsigned duration);
    bool get_variable(struct retro_variable *variable);
    std::string_view get_variable(std::string_view key) noexcept;
    bool set_variable(const char* key, const char* value);
    std::optional<retro_language> get_language() noexcept;
    bool set_geometry(const retro_game_geometry& geometry) noexcept;
    bool set_system_av_info(const retro_system_av_info& av_info) noexcept;
    /// \return The frontend's \c RETRO_VIDEO_VIEWS_STATUS_ flags,
    /// or \c nullopt if it doesn't know the call.
    std::optional<unsigned> get_video_views_status() noexcept;
    /// Tells the frontend how the frame divides into screens.
    /// The map isn't \c const because the frontend writes the recommended eye size back into it
    /// while a headset is tracking.
    bool set_video_views(retro_video_views& views) noexcept;
    bool set_memory_maps(const retro_memory_map& map) noexcept;
    bool set_memory_maps(std::span<const retro_memory_descriptor> descriptors) noexcept;
    std::optional<std::string_view> username() noexcept;
    void set_option_visible(const char* key, bool visible) noexcept;
    bool supports_power_status() noexcept;
    std::optional<retro_device_power> get_device_power() noexcept;
    bool set_hw_render(retro_hw_render_callback& callback) noexcept;

    bool supports_bitmasks();
    void input_poll();
    int16_t input_state(unsigned port, unsigned device, unsigned index, unsigned id);
    uint32_t joypad_state(unsigned port) noexcept;
    glm::i16vec2 analog_state(unsigned port, unsigned index) noexcept;
    size_t audio_sample_batch(const int16_t *data, size_t frames);
    void video_refresh(const void *data, unsigned width, unsigned height, size_t pitch);

    bool shutdown() noexcept;
    bool set_rumble_state(unsigned port, retro_rumble_effect effect, uint16_t strength) noexcept;
    bool set_rumble_state(unsigned port, uint16_t strength) noexcept;
    bool set_sensor_state(unsigned port, retro_sensor_action action, unsigned rate) noexcept;
    std::optional<float> sensor_get_input(unsigned port, unsigned id) noexcept;

    bool set_fastforwarding_override(const retro_fastforwarding_override& override) noexcept;
    bool clear_fastforwarding_override() noexcept;

    std::optional<retro_microphone_interface> get_microphone_interface() noexcept;
    bool get_camera_interface(retro_camera_callback& camInterface) noexcept;
    std::optional<bool> is_fastforwarding() noexcept;
    std::optional<retro_throttle_state> get_throttle_state() noexcept;
    std::optional<std::chrono::microseconds> last_frame_time() noexcept;

    std::optional<std::string_view> get_save_directory() noexcept;
    std::optional<std::string_view> get_save_subdirectory() noexcept;
    std::optional<std::string> get_save_path(std::string_view name) noexcept;
    std::optional<std::string> get_save_subdir_path(std::string_view name) noexcept;

    std::optional<std::string_view> get_system_directory() noexcept;
    std::optional<std::string_view> get_system_subdirectory() noexcept;
    std::optional<std::string> get_system_path(std::string_view name) noexcept;
    std::optional<std::string> get_system_subdir_path(std::string_view name) noexcept;

    namespace env {
        void init() noexcept;
        void deinit() noexcept;
    }
}

#endif //MELONDS_DS_ENVIRONMENT_HPP
