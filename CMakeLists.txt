cmake_minimum_required(VERSION 3.22)
project(screen-ink VERSION 0.1.0 LANGUAGES C CXX)

if(APPLE)
    enable_language(OBJCXX)
endif()

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# Write build/compile_commands.json for clangd and other tooling (Ninja and
# Makefile generators; clangd finds it in build/ automatically).
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

include(FetchContent)

# SDL3
set(SDL_SHARED OFF CACHE BOOL "" FORCE)
set(SDL_STATIC ON CACHE BOOL "" FORCE)
set(SDL_TEST_LIBRARY OFF CACHE BOOL "" FORCE)
set(SDL_TESTS OFF CACHE BOOL "" FORCE)
set(SDL_EXAMPLES OFF CACHE BOOL "" FORCE)
FetchContent_Declare(
    SDL3
    GIT_REPOSITORY https://github.com/libsdl-org/SDL.git
    GIT_TAG release-3.2.30
    GIT_SHALLOW TRUE
)

# glm
set(GLM_BUILD_TESTS OFF CACHE BOOL "" FORCE)
FetchContent_Declare(
    glm
    GIT_REPOSITORY https://github.com/g-truc/glm.git
    GIT_TAG 1.0.3
    GIT_SHALLOW TRUE
)

# glad (OpenGL 3.3 Core)
FetchContent_Declare(
    glad
    GIT_REPOSITORY https://github.com/Dav1dde/glad.git
    GIT_TAG v2.0.8
    GIT_SHALLOW TRUE
    SOURCE_SUBDIR cmake
)

# glad's generator is a Python script that needs jinja2. System/Homebrew Python
# often lacks it (and PEP 668 forbids a global pip install), so when it is
# missing, make a private venv in the build dir and point glad at it.
find_package(Python COMPONENTS Interpreter REQUIRED)
execute_process(
    COMMAND "${Python_EXECUTABLE}" -c "import jinja2"
    RESULT_VARIABLE _jinja2_missing OUTPUT_QUIET ERROR_QUIET
)
if(_jinja2_missing)
    set(_glad_venv "${CMAKE_BINARY_DIR}/glad-venv")
    if(WIN32)
        set(_glad_py "${_glad_venv}/Scripts/python.exe")
    else()
        set(_glad_py "${_glad_venv}/bin/python3")
    endif()
    if(NOT EXISTS "${_glad_py}")
        message(STATUS "jinja2 not found; creating ${_glad_venv} for glad")
        execute_process(COMMAND "${Python_EXECUTABLE}" -m venv "${_glad_venv}"
                        COMMAND_ERROR_IS_FATAL ANY)
    endif()
    execute_process(COMMAND "${_glad_py}" -c "import jinja2"
                    RESULT_VARIABLE _venv_jinja2_missing OUTPUT_QUIET ERROR_QUIET)
    if(_venv_jinja2_missing)
        execute_process(COMMAND "${_glad_py}" -m pip install --quiet jinja2
                        COMMAND_ERROR_IS_FATAL ANY)
    endif()
    # Set both the cache entry and the normal variable left by find_package
    # above, so glad's own find_package(Python) picks up the venv.
    set(Python_EXECUTABLE "${_glad_py}" CACHE FILEPATH "Python used by glad" FORCE)
    set(Python_EXECUTABLE "${_glad_py}")
    unset(_Python_EXECUTABLE CACHE)
    find_package(Python COMPONENTS Interpreter REQUIRED)
endif()

# stb_image_write (single header) for saving screenshots as PNG
FetchContent_Declare(
    stb
    URL https://github.com/nothings/stb/archive/6b5799bae8a1fe3792691ef4b72ae26434c3e799.tar.gz
    DOWNLOAD_EXTRACT_TIMESTAMP TRUE
)

FetchContent_MakeAvailable(SDL3 glm glad stb)

glad_add_library(glad_gl_core_33 STATIC REPRODUCIBLE API gl:core=3.3)

set(CORE_SOURCES
    src/main.cpp
    src/launcher.cpp
    src/io/png_writer.cpp
    src/core/camera.cpp
    src/core/canvas.cpp
    src/core/geometry.cpp
    src/render/gl_renderer.cpp
    src/render/hud.cpp
)

if(WIN32)
    set(PLATFORM_SOURCES src/platform/platform_win.cpp src/platform/system_win.cpp)
elseif(APPLE)
    set(PLATFORM_SOURCES src/platform/platform_mac.mm src/platform/system_mac.mm
                         src/platform/system_posix.cpp)
else()
    set(PLATFORM_SOURCES src/platform/platform_linux.cpp src/platform/system_linux.cpp
                         src/platform/system_posix.cpp)
endif()

add_executable(screen-ink
    ${CORE_SOURCES}
    ${PLATFORM_SOURCES}
)

set_target_properties(screen-ink PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}"
    RUNTIME_OUTPUT_DIRECTORY_DEBUG "${CMAKE_BINARY_DIR}"
    RUNTIME_OUTPUT_DIRECTORY_RELEASE "${CMAKE_BINARY_DIR}"
    RUNTIME_OUTPUT_DIRECTORY_RELWITHDEBINFO "${CMAKE_BINARY_DIR}"
    RUNTIME_OUTPUT_DIRECTORY_MINSIZEREL "${CMAKE_BINARY_DIR}"
)

target_include_directories(screen-ink PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/src
)
# SYSTEM: third-party header, keep our warning flags off it.
target_include_directories(screen-ink SYSTEM PRIVATE ${stb_SOURCE_DIR})

target_compile_definitions(screen-ink PRIVATE
    SCREEN_INK_SHADER_DIR="${CMAKE_CURRENT_SOURCE_DIR}/shaders"
    GLM_ENABLE_EXPERIMENTAL
)

target_link_libraries(screen-ink PRIVATE
    SDL3::SDL3-static
    glm::glm
    glad_gl_core_33
)

if(WIN32)
    target_link_libraries(screen-ink PRIVATE
        d3d11
        dxgi
        opengl32
        user32
        gdi32
        dwmapi
        advapi32
    )
    if(MINGW)
        target_compile_options(screen-ink PRIVATE -Wall -Wextra -Wpedantic)
        # Self-contained .exe: no libstdc++/libgcc/winpthread DLLs needed at runtime.
        target_link_options(screen-ink PRIVATE -static)
    elseif(MSVC)
        target_compile_options(screen-ink PRIVATE /W4)
    endif()
elseif(APPLE)
    set_source_files_properties(src/platform/platform_mac.mm src/platform/system_mac.mm PROPERTIES
        COMPILE_FLAGS "-fobjc-arc"
    )
    target_compile_options(screen-ink PRIVATE -Wall -Wextra -Wpedantic)
    target_link_libraries(screen-ink PRIVATE
        "-framework Cocoa"
        "-framework CoreGraphics"
        "-framework CoreVideo"
        "-framework QuartzCore"
        "-framework OpenGL"
        "-framework ScreenCaptureKit"
        "-framework Carbon"
    )
else()
    find_package(OpenGL REQUIRED)
    find_package(X11)
    find_package(PkgConfig QUIET)
    target_compile_options(screen-ink PRIVATE -Wall -Wextra -Wpedantic)
    target_link_libraries(screen-ink PRIVATE OpenGL::GL dl pthread)
    if(X11_FOUND)
        target_include_directories(screen-ink PRIVATE ${X11_INCLUDE_DIR})
        target_link_libraries(screen-ink PRIVATE ${X11_LIBRARIES})
        if(X11_Xshape_FOUND)
            target_link_libraries(screen-ink PRIVATE ${X11_Xext_LIB})
        endif()
    endif()
    if(PKG_CONFIG_FOUND)
        pkg_check_modules(WAYLAND_CLIENT QUIET wayland-client)
        if(WAYLAND_CLIENT_FOUND)
            target_include_directories(screen-ink PRIVATE ${WAYLAND_CLIENT_INCLUDE_DIRS})
            target_link_libraries(screen-ink PRIVATE ${WAYLAND_CLIENT_LIBRARIES})
            target_compile_definitions(screen-ink PRIVATE SCREEN_INK_HAS_WAYLAND=1)

            # wlr-layer-shell: always-on-top, per-monitor overlay surfaces on
            # wlroots-style compositors (Hyprland, Sway, river, KDE, ...).
            # Its xdg_popup reference resolves to SDL's own xdg-shell code.
            find_program(WAYLAND_SCANNER wayland-scanner)
            if(WAYLAND_SCANNER)
                set(_ls_xml ${CMAKE_CURRENT_SOURCE_DIR}/protocols/wlr-layer-shell-unstable-v1.xml)
                set(_ls_dir ${CMAKE_BINARY_DIR}/wayland-protocols)
                set(_ls_h ${_ls_dir}/wlr-layer-shell-unstable-v1-client-protocol.h)
                set(_ls_c ${_ls_dir}/wlr-layer-shell-unstable-v1-protocol.c)
                file(MAKE_DIRECTORY ${_ls_dir})
                add_custom_command(
                    OUTPUT ${_ls_h} ${_ls_c}
                    COMMAND ${WAYLAND_SCANNER} client-header ${_ls_xml} ${_ls_h}
                    COMMAND ${WAYLAND_SCANNER} private-code ${_ls_xml} ${_ls_c}
                    DEPENDS ${_ls_xml}
                    COMMENT "Generating wlr-layer-shell protocol code"
                )
                target_sources(screen-ink PRIVATE ${_ls_h} ${_ls_c})
                target_include_directories(screen-ink PRIVATE ${_ls_dir})
                target_compile_definitions(screen-ink PRIVATE SCREEN_INK_HAS_LAYER_SHELL=1)
            else()
                message(WARNING "wayland-scanner not found: no always-on-top overlay on Wayland "
                                "(screen-ink will run through XWayland instead)")
            endif()
        endif()
    endif()
endif()

add_custom_command(TARGET screen-ink POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_directory
        ${CMAKE_CURRENT_SOURCE_DIR}/shaders
        $<TARGET_FILE_DIR:screen-ink>/shaders
)

enable_testing()
add_test(NAME self_test COMMAND screen-ink --self-test)
add_test(NAME cli_help COMMAND screen-ink --help)
