macro(define_git_dependency_vars name default_url default_tag)
    string(TOUPPER ${name} VAR_NAME)
    string(MAKE_C_IDENTIFIER ${VAR_NAME} VAR_NAME)

    if (NOT ${VAR_NAME}_REPOSITORY_URL)
        set(
                "${VAR_NAME}_REPOSITORY_URL"
                "${default_url}"
                CACHE STRING
                "${name} repository URL. Set this to use a fork."
                FORCE
        )
    endif ()

    if (NOT ${VAR_NAME}_REPOSITORY_TAG)
        set(
                "${VAR_NAME}_REPOSITORY_TAG"
                "${default_tag}"
                CACHE STRING
                "${name} repository commit hash or tag. Set this when using a new version or a custom branch."
                FORCE
        )
    endif ()
endmacro()

function(fetch_dependency name default_url default_tag)
    # anything after the tag goes to FetchContent_Declare (PATCH_COMMAND ...)
    define_git_dependency_vars(${name} ${default_url} ${default_tag})

    if (FETCHCONTENT_SOURCE_DIR_${VAR_NAME})
        message(STATUS "Using ${name}: ${FETCHCONTENT_SOURCE_DIR_${VAR_NAME}} (local)")
    else()
        message(STATUS "Using ${name}: ${${VAR_NAME}_REPOSITORY_URL} (ref ${${VAR_NAME}_REPOSITORY_TAG})")
    endif()

    FetchContent_Declare(
        ${name}
        GIT_REPOSITORY "${${VAR_NAME}_REPOSITORY_URL}"
        GIT_TAG "${${VAR_NAME}_REPOSITORY_TAG}"
        ${ARGN}
    )

    FetchContent_GetProperties(${name})
endfunction()

if (NINTENDO_SWITCH2 AND ENABLE_JIT)
    # Switch 2 (libounce): the JIT's code memory comes from jitCreate, and
    # there is no fast memory (src/switch2/melonDS-jit.patch)
    find_package(Git REQUIRED)
    fetch_dependency(melonDS "https://github.com/JesseTG/melonDS" "jtg/fix-uninitialized-opengl"
        PATCH_COMMAND "${GIT_EXECUTABLE}" apply --whitespace=nowarn "${CMAKE_CURRENT_SOURCE_DIR}/src/switch2/melonDS-jit.patch"
        UPDATE_DISCONNECTED TRUE)
else ()
    fetch_dependency(melonDS "https://github.com/JesseTG/melonDS" "jtg/fix-uninitialized-opengl")
endif ()
fetch_dependency(libretro-common "https://github.com/libretro/libretro-common" "fa8a1b5")
fetch_dependency("embed-binaries" "https://github.com/andoalon/embed-binaries" "078b62b")
fetch_dependency(glm "https://github.com/g-truc/glm" "6f14f47")
fetch_dependency(libslirp "https://github.com/JesseTG/libslirp-mirror" "e61dbd4")
fetch_dependency(pntr "https://github.com/robloach/pntr" "a47fe16")
fetch_dependency(fmt "https://github.com/fmtlib/fmt" "12.2.0")
fetch_dependency(yamc "https://github.com/yohhoy/yamc" "4e015a7")
fetch_dependency(span-lite "https://github.com/martinmoene/span-lite" "f63fe29")
fetch_dependency(date "https://github.com/HowardHinnant/date" "v3.0.5")

# We build zlib from source because some distributions (e.g. Ubuntu) ship a static library
# that wasn't compiled with -fPIC, which causes linking errors when building a shared library.
fetch_dependency(zlib "https://github.com/madler/zlib" "v1.3.2")

if (TRACY_ENABLE)
    fetch_dependency(tracy "https://github.com/wolfpld/tracy" "v0.14.1")
endif()

set(CMAKE_MODULE_PATH "${FETCHCONTENT_BASE_DIR}/melonds-src/cmake" "${FETCHCONTENT_BASE_DIR}/embed-binaries-src/cmake" "${CMAKE_MODULE_PATH}")
set(BUILD_STATIC ON)
set(BUILD_STATIC_LIBS ON)
set(BUILD_QT_SDL OFF)
set(ENABLE_GDBSTUB OFF)
set(GLM_BUILD_LIBRARY ON CACHE BOOL "" FORCE)
set(GLM_ENABLE_CXX_17 ON CACHE BOOL "" FORCE)
option(ENABLE_TESTING "Enable unit testing." OFF)
# zlib's example programs are registered as CTest tests, which would otherwise show
# up alongside (and be run by) melonDS DS's own suite. Turning them off also drops
# the minigzip binaries, which we never built anyway.
# (This option was named ZLIB_BUILD_EXAMPLES before zlib 1.3.2.)
set(ZLIB_BUILD_TESTING OFF CACHE BOOL "" FORCE)
# We only ever link against zlibstatic; the shared library is unused,
# and its test executables fail to link on iOS and tvOS.
set(ZLIB_BUILD_SHARED OFF CACHE BOOL "" FORCE)
set(ZLIB_INSTALL OFF CACHE BOOL "" FORCE)
if (${CMAKE_MAJOR_VERSION} VERSION_GREATER_EQUAL 4)
    # Needed for https://github.com/JesseTG/melonds-ds/issues/265
    # yamc's stated minimum CMake version is 3.2,
    # but it configures and builds fine with CMake 4.
    # Setting the policy version to 3.5
    # lets us fix this without having to fork yamc.
    set(CMAKE_POLICY_VERSION_MINIMUM 3.5)
endif ()
FetchContent_MakeAvailable(melonDS libretro-common embed-binaries glm zlib libslirp pntr fmt yamc span-lite date)

if (NINTENDO_SWITCH2)
    # what the patch keys on; PUBLIC, since melonDS's headers lay out
    # ARMJIT_Memory by it and the core includes them too
    target_compile_definitions(core PUBLIC __SWITCH2__)
endif ()

if (TRACY_ENABLE)
    set(BUILD_SHARED_LIBS OFF)
    option(TRACY_DELAYED_INIT "" ON)
    option(TRACY_MANUAL_LIFETIME "" ON)
    option(TRACY_ON_DEMAND "" ON)
    option(TRACY_STATIC "" ON)
    FetchContent_MakeAvailable(tracy)
endif()
