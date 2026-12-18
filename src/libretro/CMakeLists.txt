set(CMAKE_CXX_STANDARD 17)
set(CMAKE_POSITION_INDEPENDENT_CODE ON)

include(embed-binaries)

if (BUILD_AS_SHARED_LIBRARY)
    set(LIBRARY_TYPE SHARED)
else ()
    set(LIBRARY_TYPE MODULE)
endif ()

# Mirror melonDS's LTO settings so our objects and melonDS's are both bitcode.
# (Mixed LTO/non-LTO breaks emulated-TLS symbols like NDS::Current on Android/MinGW.)
if (ENABLE_LTO_RELEASE)
    set(CMAKE_INTERPROCEDURAL_OPTIMIZATION_RELEASE TRUE)
endif ()
if (ENABLE_LTO)
    set(CMAKE_INTERPROCEDURAL_OPTIMIZATION TRUE)
endif ()

add_library(melondsds_libretro ${LIBRARY_TYPE}
    buffer.cpp
    buffer.hpp
    camera.cpp
    camera.hpp
    config/config.hpp
    config/config.cpp
    config/console.hpp
    config/console.cpp
    config/constants.cpp
    config/constants.hpp
    config/definitions.hpp
    config/definitions/audio.hpp
    config/definitions/categories.hpp
    config/definitions/cpu.hpp
    config/definitions/firmware.hpp
    config/definitions/network.hpp
    config/definitions/osd.hpp
    config/definitions/screen.hpp
    config/definitions/system.hpp
    config/definitions/video.hpp
    config/parse.cpp
    config/parse.hpp
    config/types.hpp
    config/visibility.hpp
    config/visibility.cpp
    console/dsi.cpp
    console/dsi.hpp
    constants.hpp
    core/core.cpp
    core/core.hpp
    core/tasks.cpp
    core/test.cpp
    core/test.hpp
    environment.cpp
    environment.hpp
    exceptions.cpp
    exceptions.hpp
    format.cpp
    format.hpp
    glsym_private.cpp
    glsym_private.h
    info.cpp
    info.hpp
    input/cursor.cpp
    input/cursor.hpp
    input/input.cpp
    input/input.hpp
    input/joypad.cpp
    input/joypad.hpp
    input/motion.cpp
    input/motion.hpp
    input/pointer.cpp
    input/pointer.hpp
    input/rumble.cpp
    input/rumble.hpp
    input/solar.cpp
    input/solar.hpp
    libretro.cpp
    libretro.hpp
    math.hpp
    message/error.cpp
    message/error.hpp
    microphone.cpp
    microphone.hpp
    net/pcap.hpp
    net/net.cpp
    net/net.hpp
    net/mp.cpp
    net/mp.hpp
    platform/aac.cpp
    platform/camera.cpp
    platform/file.cpp
    platform/lan.cpp
    platform/mic.cpp
    platform/mp.cpp
    platform/mutex.cpp
    platform/platform.cpp
    platform/semaphore.cpp
    platform/thread.cpp
    PlatformOGLPrivate.h
    render/render.cpp
    render/render.hpp
    render/software.cpp
    render/software.hpp
    retro/dirent.cpp
    retro/dirent.hpp
    retro/file.cpp
    retro/file.hpp
    retro/http.cpp
    retro/http.hpp
    retro/info.cpp
    retro/info.hpp
    retro/microphone.cpp
    retro/microphone.hpp
    retro/resampler.cpp
    retro/resampler.hpp
    retro/scaler.cpp
    retro/scaler.hpp
    retro/task_queue.cpp
    retro/task_queue.hpp
    retro/threads.cpp
    retro/threads.hpp
    screenlayout.cpp
    screenlayout.hpp
    std/chrono.hpp
    std/semaphore.hpp
    std/span.hpp
    sram.cpp
    sram.hpp
    tracy.hpp
    tracy/client.hpp
    tracy/opengl.hpp
    utils.cpp
    utils.hpp
    ../pntr/pntr.c
)

target_include_directories(melondsds_libretro SYSTEM PUBLIC
    fmt::fmt
    "${libretro-common_SOURCE_DIR}/include"
    "${melonDS_SOURCE_DIR}/src"
    glm::glm
    pntr
    "${yamc_SOURCE_DIR}/include"
    nonstd::span-lite
    date
    )

target_include_directories(melondsds_libretro PRIVATE "${CMAKE_SOURCE_DIR}/src/libretro")

embed_binaries(libretro-assets
    ASSET
        NAME "melondsds_vertex_shader"
        PATH "glsl/melondsds.vert"
        BYTE_TYPE char
        NULL_TERMINATE
    ASSET
        NAME "melondsds_fragment_shader"
        PATH "glsl/melondsds.frag"
        BYTE_TYPE char
        NULL_TERMINATE
    ASSET
        NAME "melondsds_default_wfc_config"
        PATH "assets/wfc.cfg"
        BYTE_TYPE char
        NULL_TERMINATE
    ASSET
        NAME "melondsds_graphic_error"
        PATH "assets/melon-error.png"
    ASSET
        NAME "melondsds_graphic_sorry"
        PATH "assets/melon-sorry.png"
    ASSET
        NAME "melondsds_error_title_font"
        PATH "assets/OpenSans-ExtraBold.ttf"
    ASSET
        NAME "melondsds_error_body_font"
        PATH "assets/OpenSans_Condensed-SemiBold.ttf"
)

add_common_definitions(melondsds_libretro)

if (ENABLE_THREADED_RENDERER)
    target_compile_definitions(melondsds_libretro PUBLIC ENABLE_THREADED_RENDERER HAVE_THREADED_RENDERER)
endif ()

if (HAVE_NETWORKING)
    target_sources(melondsds_libretro PRIVATE
        ${melonDS_SOURCE_DIR}/src/net/Net_Slirp.cpp
        ${melonDS_SOURCE_DIR}/src/net/Net_Slirp.h
        ${melonDS_SOURCE_DIR}/src/net/Net.cpp
        ${melonDS_SOURCE_DIR}/src/net/Net.h
        ${melonDS_SOURCE_DIR}/src/net/NetDriver.h
        ${melonDS_SOURCE_DIR}/src/net/LocalMP.cpp
        ${melonDS_SOURCE_DIR}/src/net/LocalMP.h
        ${melonDS_SOURCE_DIR}/src/net/PacketDispatcher.cpp
        ${melonDS_SOURCE_DIR}/src/net/PacketDispatcher.h
        platform/lan.cpp
    )

    target_include_directories(melondsds_libretro SYSTEM PRIVATE "${melonDS_SOURCE_DIR}/src/net")

    if (HAVE_NETWORKING_DIRECT_MODE)
        target_sources(melondsds_libretro PRIVATE
            ${melonDS_SOURCE_DIR}/src/net/Net_PCap.cpp
            ${melonDS_SOURCE_DIR}/src/net/Net_PCap.h
        )
    endif()
endif ()

if (TRACY_ENABLE)
    target_sources(melondsds_libretro PRIVATE tracy/memory.cpp)

    if (HAVE_OPENGL OR HAVE_OPENGLES)
        target_sources(melondsds_libretro PRIVATE tracy/opengl.cpp)
    endif()
endif ()

if (HAVE_OPENGL OR HAVE_OPENGLES)
    target_sources(melondsds_libretro PRIVATE
        render/opengl.cpp
        render/opengl.hpp
    )
endif()

if (HAVE_OPENGL)
    # OpenGL is deliberately not linked;
    # every OpenGL function (even the ancient 1.0/1.1 ones)
    # is loaded at runtime through the frontend's get_proc_address.
    # See PlatformOGLPrivate.h for details.
    target_include_directories(melondsds_libretro SYSTEM PUBLIC "${OPENGL_INCLUDE_DIR}")
elseif (HAVE_OPENGLES1)
    target_link_libraries(melondsds_libretro PUBLIC OpenGLES::OpenGLESv1)
    target_include_directories(melondsds_libretro SYSTEM PUBLIC "${OpenGLES_V1_INCLUDE_DIR}")
elseif (HAVE_OPENGLES2)
    target_link_libraries(melondsds_libretro PUBLIC OpenGLES::OpenGLESv2)
    target_include_directories(melondsds_libretro SYSTEM PUBLIC "${OpenGLES_V2_INCLUDE_DIR}")
elseif (HAVE_OPENGLES3)
    target_link_libraries(melondsds_libretro PUBLIC OpenGLES::OpenGLESv3)
    target_include_directories(melondsds_libretro SYSTEM PUBLIC "${OpenGLES_V3_INCLUDE_DIR}")
elseif (HAVE_OPENGLES31)
    target_link_libraries(melondsds_libretro PUBLIC OpenGLES::OpenGLESv31)
    target_include_directories(melondsds_libretro SYSTEM PUBLIC "${OpenGLES_V31_INCLUDE_DIR}")
elseif (HAVE_OPENGLES32)
    target_link_libraries(melondsds_libretro PUBLIC OpenGLES::OpenGLESv32)
    target_include_directories(melondsds_libretro SYSTEM PUBLIC "${OpenGLES_V32_INCLUDE_DIR}")
endif ()

get_target_property(MELONDS_CORE_INTERFACE_DEFINITIONS core INTERFACE_COMPILE_DEFINITIONS)
if (JIT_ENABLED IN_LIST MELONDS_CORE_INTERFACE_DEFINITIONS)
    # JIT_ENABLED itself comes from melonDS's `core` target; defining it here too
    # would let the two disagree and change melonDS::NDS's layout underneath us.
    target_compile_definitions(melondsds_libretro PUBLIC HAVE_JIT ENABLE_JIT)

    if (NOT APPLE)
        target_compile_definitions(melondsds_libretro PUBLIC HAVE_JIT_FASTMEM)
        # melonDS doesn't support FastMem on macOS
    endif ()
elseif (ENABLE_JIT)
    message(FATAL_ERROR "ENABLE_JIT is ON, but melonDS's `core` target was built without JIT_ENABLED.")
endif ()


# libretro cores do not start with "lib"
set_target_properties(melondsds_libretro PROPERTIES PREFIX "")

# Some platforms or compilers don't use the expected suffixes for shared libraries
if (NINTENDO_SWITCH2)
    # Switch 2 (libounce): an ELF shared object, made into an NRO by elf2nro
    set_target_properties(melondsds_libretro PROPERTIES SUFFIX "${LIBRETRO_SUFFIX}.elf" NO_SONAME TRUE)
    # libounce loads a core only if its DT_SONAME is the NRO's file name
    target_link_options(melondsds_libretro PRIVATE "-Wl,-soname,melondsds_libretro${LIBRETRO_SUFFIX}.nro")
elseif (APPLE)
    set_target_properties(melondsds_libretro PROPERTIES SUFFIX ".dylib")
elseif(ANDROID)
    set_target_properties(melondsds_libretro PROPERTIES SUFFIX "_android.so")
elseif (UNIX)
    set_target_properties(melondsds_libretro PROPERTIES SUFFIX ".so")
elseif (WIN32)
    set_target_properties(melondsds_libretro PROPERTIES SUFFIX ".dll")
endif ()

if (WIN32 AND MINGW)
    target_link_options(melondsds_libretro PUBLIC -static-libgcc -static-libstdc++ -static)
endif()

if (UNIX AND NOT APPLE)
    # Export only retro_* so the frontend's libraries can't preempt the core's own symbols
    target_link_options(melondsds_libretro PRIVATE "LINKER:--version-script=${CMAKE_CURRENT_SOURCE_DIR}/link.T")
    set_target_properties(melondsds_libretro PROPERTIES LINK_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/link.T")
endif()

if (CMAKE_CXX_COMPILER_ID STREQUAL "GNU" OR CMAKE_CXX_COMPILER_ID MATCHES "(.+)?Clang")
    target_compile_options(melondsds_libretro PUBLIC -Werror=return-type)
    # For some reason, C++ allows functions to not return values in all code paths.
    # This has tripped me up before, so I'm forcing it to be an error.
endif()

configure_file("${CMAKE_CURRENT_SOURCE_DIR}/version.hpp.in" "${CMAKE_CURRENT_BINARY_DIR}/version.hpp")

target_compile_definitions(melondsds_libretro PUBLIC
    GLM_ENABLE_EXPERIMENTAL
    PNTR_ENABLE_DEFAULT_FONT
    PNTR_ENABLE_FILTER_SMOOTH
    PNTR_ENABLE_TTF
    PNTR_ENABLE_VARGS
    PNTR_PIXELFORMAT_ARGB
    PNTR_ENABLE_MATH
    STB_IMAGE_STATIC # To avoid using any dynamically-linked STB implementations
)

target_compile_definitions(melondsds_libretro PUBLIC MELONDS_GL_HEADER="PlatformOGLPrivate.h")
target_compile_definitions(core PUBLIC MELONDS_GL_HEADER="PlatformOGLPrivate.h")

if (WIN32)
    # melonDS used to set these on its own "core" target with PUBLIC visibility,
    # but it now uses add_definitions in its top-level CMakeLists.txt instead;
    # that doesn't propagate to us, since we're the parent project.
    target_compile_definitions(melondsds_libretro PUBLIC WIN32_LEAN_AND_MEAN NOMINMAX)
endif ()

target_link_libraries(melondsds_libretro PUBLIC libretro-common core libretro-assets glm::glm pntr fmt::fmt date nonstd::span-lite)

if (HAVE_NETWORKING)
    target_compile_definitions(melondsds_libretro PUBLIC BUILDING_LIBSLIRP)
    target_link_libraries(melondsds_libretro PUBLIC slirp)

    if (WIN32)
        target_link_libraries(melondsds_libretro PRIVATE ws2_32 iphlpapi)
    endif()
endif()

if (TRACY_ENABLE)
    target_link_libraries(melondsds_libretro PUBLIC TracyClient)
    target_include_directories(melondsds_libretro SYSTEM PUBLIC TracyClient)
    target_compile_definitions(melondsds_libretro PUBLIC HAVE_TRACY)
endif()

if (CMAKE_BUILD_TYPE STREQUAL "Debug")
    message(STATUS "Defining DEBUG in melondsds_libretro and libretro-common targets")
    target_compile_definitions(melondsds_libretro PUBLIC DEBUG)
    target_compile_definitions(libretro-common PUBLIC DEBUG)
endif ()
