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

FetchContent_MakeAvailable(SDL3 glm glad)

glad_add_library(glad_gl_core_33 STATIC REPRODUCIBLE API gl:core=3.3)

set(CORE_SOURCES
    src/main.cpp
    src/core/camera.cpp
    src/core/canvas.cpp
    src/core/geometry.cpp
    src/render/gl_renderer.cpp
    src/render/hud.cpp
)

if(WIN32)
    set(PLATFORM_SOURCES src/platform/platform_win.cpp)
elseif(APPLE)
    set(PLATFORM_SOURCES src/platform/platform_mac.mm)
else()
    set(PLATFORM_SOURCES src/platform/platform_linux.cpp)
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
    )
    if(MINGW)
        target_compile_options(screen-ink PRIVATE -Wall -Wextra -Wpedantic)
        # Self-contained .exe: no libstdc++/libgcc/winpthread DLLs needed at runtime.
        target_link_options(screen-ink PRIVATE -static)
    elseif(MSVC)
        target_compile_options(screen-ink PRIVATE /W4)
    endif()
elseif(APPLE)
    set_source_files_properties(src/platform/platform_mac.mm PROPERTIES
        COMPILE_FLAGS "-ObjC++ -fobjc-arc"
    )
    target_compile_options(screen-ink PRIVATE -Wall -Wextra -Wpedantic)
    target_link_libraries(screen-ink PRIVATE
        "-framework Cocoa"
        "-framework CoreGraphics"
        "-framework CoreVideo"
        "-framework QuartzCore"
        "-framework OpenGL"
        "-framework ScreenCaptureKit"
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
