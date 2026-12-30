cmake_minimum_required(VERSION 3.21)
project(ls_paint LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

option(LSP_ENABLE_CCACHE "Use ccache as compiler launcher when available" ON)
option(LSP_ENABLE_LTO "Enable link-time optimization in Release builds" ON)
option(LSP_ENABLE_PCH "Enable precompiled headers for core C++ targets" ON)
option(LSP_STRIP_RELEASE "Strip symbols from ls_paint in Release builds" ON)

if(LSP_ENABLE_CCACHE AND NOT CMAKE_C_COMPILER_LAUNCHER AND NOT CMAKE_CXX_COMPILER_LAUNCHER)
    find_program(_lsp_ccache ccache)
    if(_lsp_ccache)
        set(CMAKE_C_COMPILER_LAUNCHER "${_lsp_ccache}")
        set(CMAKE_CXX_COMPILER_LAUNCHER "${_lsp_ccache}")
    endif()
endif()

# A plain `cmake -B build` leaves the build type empty, which compiles the
# brush engine and the preview cache with no optimisation at all.
if(NOT CMAKE_BUILD_TYPE AND NOT CMAKE_CONFIGURATION_TYPES)
    set(CMAKE_BUILD_TYPE Release CACHE STRING "Build type" FORCE)
endif()

include(FetchContent)

set(SLINT_CARGO_RELEASE_PROFILE ON CACHE BOOL "Force Slint Cargo release profile" FORCE)

FetchContent_Declare(
    Slint
    GIT_REPOSITORY https://github.com/slint-ui/slint.git
    GIT_TAG        v1.19.1
    SOURCE_SUBDIR  api/cpp
)

set(SLINT_FEATURE_INTERPRETER OFF CACHE BOOL "" FORCE)
set(SLINT_FEATURE_LIVE_PREVIEW OFF CACHE BOOL "" FORCE)
set(SLINT_FEATURE_RENDERER_FEMTOVG OFF CACHE BOOL "" FORCE)
set(SLINT_FEATURE_RENDERER_SOFTWARE OFF CACHE BOOL "" FORCE)
set(SLINT_FEATURE_RENDERER_SKIA ON CACHE BOOL "" FORCE)
# The GPU canvas needs a window that draws with OpenGL, which Skia only offers
# when built with it.
set(SLINT_FEATURE_RENDERER_SKIA_OPENGL ON CACHE BOOL "" FORCE)

# Compile @image-url assets into the binary instead of reading them from disk
# at run time. embed-for-software-renderer pre-decodes them for the renderer
# this build enables.
set(DEFAULT_SLINT_EMBED_RESOURCES embed-files CACHE STRING "How the Slint compiler embeds @image-url assets" FORCE)

# Slint defaults BUILD_SHARED_LIBS to ON, but once the OFF below lands in the
# cache, a reconfigure builds Slint as a static library. That puts a large
# libslint_cpp.a into the install tree and the packages. Keep Slint shared.
set(BUILD_SHARED_LIBS ON CACHE BOOL "" FORCE)

FetchContent_MakeAvailable(Slint)

# Cargo warns on every build about a workspace package description that no
# Slint crate inherits. Drop the unused field from the fetched source.
set(_slint_cargo_toml "${slint_SOURCE_DIR}/Cargo.toml")
file(READ "${_slint_cargo_toml}" _slint_cargo)
if(_slint_cargo MATCHES "description = \"Declarative GUI toolkit")
    string(REGEX REPLACE "description = \"Declarative GUI toolkit[^\n]*\n" "" _slint_cargo "${_slint_cargo}")
    file(WRITE "${_slint_cargo_toml}" "${_slint_cargo}")
endif()

# jemalloc appends inherited Make flags to Cargo's flags, turning options into targets.
corrosion_set_env_vars(slint_cpp "MAKEFLAGS=")
corrosion_set_env_vars(slint-compiler "MAKEFLAGS=")

# stb: single-header image and font decoding. Only headers are used, so this
# just populates the source tree.
FetchContent_Declare(
    stb
    GIT_REPOSITORY https://github.com/nothings/stb.git
    GIT_TAG        master
)
FetchContent_MakeAvailable(stb)

# libjpeg-turbo: JPEG decoding. stb's decoder rejects some valid progressive
# files. Its build system refuses to be added as a subdirectory, so it is built
# on its own and imported.
include(ExternalProject)
set(_ljt_install "${CMAKE_BINARY_DIR}/libjpeg-turbo-install")
if(MSVC)
    set(_ljt_library "${_ljt_install}/lib/turbojpeg-static${CMAKE_STATIC_LIBRARY_SUFFIX}")
else()
    set(_ljt_library "${_ljt_install}/lib/${CMAKE_STATIC_LIBRARY_PREFIX}turbojpeg${CMAKE_STATIC_LIBRARY_SUFFIX}")
endif()
set(_ljt_args
    -DCMAKE_INSTALL_PREFIX=${_ljt_install}
    -DCMAKE_INSTALL_LIBDIR=lib
    -DCMAKE_BUILD_TYPE=Release
    -DCMAKE_POSITION_INDEPENDENT_CODE=ON
    -DENABLE_SHARED=OFF
    -DENABLE_STATIC=ON
    -DWITH_TURBOJPEG=ON
    -DWITH_JAVA=OFF
    -DWITH_FUZZ=OFF)
foreach(_ljt_var CMAKE_TOOLCHAIN_FILE CMAKE_C_COMPILER CMAKE_C_COMPILER_LAUNCHER CMAKE_MSVC_RUNTIME_LIBRARY
        CMAKE_OSX_ARCHITECTURES CMAKE_OSX_DEPLOYMENT_TARGET)
    if(DEFINED ${_ljt_var} AND NOT "${${_ljt_var}}" STREQUAL "")
        list(APPEND _ljt_args -D${_ljt_var}=${${_ljt_var}})
    endif()
endforeach()
ExternalProject_Add(libjpeg_turbo_build
    GIT_REPOSITORY https://github.com/libjpeg-turbo/libjpeg-turbo.git
    GIT_TAG        3.1.0
    GIT_SHALLOW    TRUE
    UPDATE_COMMAND ""
    PREFIX         "${CMAKE_BINARY_DIR}/libjpeg-turbo"
    CMAKE_ARGS     ${_ljt_args}
    BUILD_BYPRODUCTS "${_ljt_library}"
)
file(MAKE_DIRECTORY "${_ljt_install}/include")
add_library(turbojpeg_static STATIC IMPORTED GLOBAL)
set_target_properties(turbojpeg_static PROPERTIES
    IMPORTED_LOCATION "${_ljt_library}"
    INTERFACE_INCLUDE_DIRECTORIES "${_ljt_install}/include")
add_dependencies(turbojpeg_static libjpeg_turbo_build)

# clip: the system clipboard, used for cut, copy and paste. Vendored because its
# CMake probes the platform libraries it links against.
set(CLIP_EXAMPLES OFF CACHE BOOL "" FORCE)
set(CLIP_TESTS OFF CACHE BOOL "" FORCE)
set(CLIP_INSTALL OFF CACHE BOOL "" FORCE)
set(CLIP_ENABLE_IMAGE ON CACHE BOOL "" FORCE)
add_subdirectory(third_party/clip)

set(BUILD_SHARED_LIBS OFF CACHE BOOL "" FORCE)
set(WEBP_BUILD_ANIM_UTILS OFF CACHE BOOL "" FORCE)
set(WEBP_BUILD_CWEBP OFF CACHE BOOL "" FORCE)
set(WEBP_BUILD_DWEBP OFF CACHE BOOL "" FORCE)
set(WEBP_BUILD_GIF2WEBP OFF CACHE BOOL "" FORCE)
set(WEBP_BUILD_IMG2WEBP OFF CACHE BOOL "" FORCE)
set(WEBP_BUILD_VWEBP OFF CACHE BOOL "" FORCE)
set(WEBP_BUILD_WEBPINFO OFF CACHE BOOL "" FORCE)
set(WEBP_BUILD_WEBPMUX OFF CACHE BOOL "" FORCE)
set(WEBP_BUILD_EXTRAS OFF CACHE BOOL "" FORCE)
FetchContent_Declare(
    libwebp
    GIT_REPOSITORY https://github.com/webmproject/libwebp.git
    GIT_TAG        v1.5.0
    GIT_SHALLOW    TRUE
    EXCLUDE_FROM_ALL
)
FetchContent_MakeAvailable(libwebp)

set(JPEGXL_STATIC OFF CACHE BOOL "" FORCE)
set(JPEGXL_ENABLE_TOOLS OFF CACHE BOOL "" FORCE)
set(JPEGXL_ENABLE_VIEWERS OFF CACHE BOOL "" FORCE)
set(JPEGXL_ENABLE_DEVTOOLS OFF CACHE BOOL "" FORCE)
set(JPEGXL_ENABLE_DOXYGEN OFF CACHE BOOL "" FORCE)
set(JPEGXL_ENABLE_MANPAGES OFF CACHE BOOL "" FORCE)
set(JPEGXL_ENABLE_BENCHMARK OFF CACHE BOOL "" FORCE)
set(JPEGXL_ENABLE_EXAMPLES OFF CACHE BOOL "" FORCE)
set(JPEGXL_ENABLE_JNI OFF CACHE BOOL "" FORCE)
set(JPEGXL_ENABLE_SJPEG OFF CACHE BOOL "" FORCE)
set(JPEGXL_ENABLE_OPENEXR OFF CACHE BOOL "" FORCE)
set(JPEGXL_ENABLE_PLUGINS OFF CACHE BOOL "" FORCE)
set(JPEGXL_ENABLE_JPEGLI OFF CACHE BOOL "" FORCE)
set(JPEGXL_ENABLE_JPEGLI_LIBJPEG OFF CACHE BOOL "" FORCE)
set(BUILD_TESTING OFF CACHE BOOL "" FORCE)
FetchContent_Declare(
    libjxl
    GIT_REPOSITORY https://github.com/libjxl/libjxl.git
    GIT_TAG        v0.11.1
    GIT_SHALLOW    TRUE
    GIT_SUBMODULES third_party/brotli third_party/highway third_party/skcms
    EXCLUDE_FROM_ALL
)
FetchContent_MakeAvailable(libjxl)

# GCC 16's warnings in libjxl's encoder and skcms are false positives that are
# not worth patching in fetched sources.
if(CMAKE_CXX_COMPILER_ID STREQUAL "GNU")
    foreach(_jxl_target jxl jxl_cms jxl_dec-obj jxl_enc-obj)
        if(TARGET ${_jxl_target})
            target_compile_options(${_jxl_target} PRIVATE
                -Wno-dangling-pointer -Wno-maybe-uninitialized -Wno-array-bounds
                -Wno-stringop-overflow)
        endif()
    endforeach()
endif()

# sqlite3: the vendored public-domain amalgamation, for the settings store. It
# is a library of its own so the 250k-line file is compiled once and nothing
# else pays to rebuild it.
add_library(sqlite3 STATIC third_party/sqlite3/sqlite3.c)
target_include_directories(sqlite3 SYSTEM PUBLIC ${CMAKE_SOURCE_DIR}/third_party/sqlite3)
target_compile_definitions(sqlite3 PRIVATE
    SQLITE_DEFAULT_MEMSTATUS=0
    SQLITE_DQS=0
    SQLITE_LIKE_DOESNT_MATCH_BLOBS
    SQLITE_MAX_EXPR_DEPTH=0
    SQLITE_OMIT_COMPLETE
    SQLITE_OMIT_DECLTYPE
    SQLITE_OMIT_DEPRECATED
    SQLITE_OMIT_LOAD_EXTENSION
    SQLITE_OMIT_PROGRESS_CALLBACK
    SQLITE_OMIT_SHARED_CACHE
    SQLITE_OMIT_TCL_VARIABLE
    SQLITE_OMIT_UTF16
    SQLITE_THREADSAFE=2
)
if(NOT MSVC)
    target_compile_options(sqlite3 PRIVATE
        $<$<CONFIG:Release>:-Os>
        $<$<CONFIG:Release>:-ffunction-sections>
        $<$<CONFIG:Release>:-fdata-sections>
    )
endif()

find_package(Threads REQUIRED)

# Layered core libraries without Slint dependencies.
add_library(lsp_util STATIC
    src/util/diag/log.cpp
    src/util/parallel.cpp
)
target_include_directories(lsp_util PUBLIC ${CMAKE_SOURCE_DIR}/src)
target_link_libraries(lsp_util PUBLIC Threads::Threads)

add_library(lsp_platform STATIC
    src/platform/clipboard.cpp
    src/platform/file_open.cpp
    src/platform/font_catalog.cpp
    src/platform/language.cpp
    src/platform/memory_info.cpp
    src/platform/native_file_dialog.cpp
    src/platform/path_text.cpp
    src/platform/platform_paths.cpp
    src/platform/pointer_history.cpp
    src/platform/process.cpp
    src/platform/screen_geometry.cpp
)
target_include_directories(lsp_platform PUBLIC ${CMAKE_SOURCE_DIR}/src)
# portable-file-dialogs: the system's own open and save dialogs, header only.
target_include_directories(lsp_platform SYSTEM PRIVATE ${CMAKE_SOURCE_DIR}/third_party/portable-file-dialogs)
target_link_libraries(lsp_platform PUBLIC lsp_util Threads::Threads)
target_link_libraries(lsp_platform PRIVATE clip)
if(WIN32)
    target_sources(lsp_platform PRIVATE src/platform/font_catalog_windows.cpp)
    target_link_libraries(lsp_platform PRIVATE dwrite shell32 ole32 user32 gdi32)
else()
    find_package(Fontconfig REQUIRED)
    target_sources(lsp_platform PRIVATE src/platform/font_catalog_linux.cpp)
    target_link_libraries(lsp_platform PRIVATE Fontconfig::Fontconfig)
    find_package(PkgConfig REQUIRED)
    pkg_check_modules(ScreenLibraries REQUIRED IMPORTED_TARGET xcb-randr wayland-client)
    target_link_libraries(lsp_platform PRIVATE PkgConfig::ScreenLibraries)
endif()

add_library(lsp_domain STATIC
    src/drawing/brushes/brush.cpp
    src/drawing/brushes/brush_planner.cpp
    src/drawing/brushes/stroke_rasterizer.cpp
    src/core/blend_modes.cpp
    src/core/blur.cpp
    src/core/canvas_document.cpp
    src/core/color.cpp
    src/core/pixel_buffer.cpp
    src/core/pixel_delta.cpp
    src/core/pixel_ops.cpp
    src/core/raster.cpp
    src/core/warp.cpp
    src/drawing/history/commands/paint_stroke_command.cpp
    src/drawing/history/commands/selection_edit_command.cpp
    src/drawing/history/history_stack.cpp
    src/drawing/selection/selection_mask.cpp
    src/drawing/selection/selection_ops.cpp
    src/drawing/tools/brush_stroke_tool.cpp
    src/drawing/tools/dropper_tool.cpp
    src/drawing/tools/fill_tool.cpp
    src/drawing/tools/selection_tool.cpp
    src/drawing/tools/shape_tool.cpp
    src/drawing/tools/stroke_recorder.cpp
    src/drawing/tools/text_tool.cpp
    src/drawing/tools/tool_registry.cpp
)
target_include_directories(lsp_domain PUBLIC ${CMAKE_SOURCE_DIR}/src)
# The text tool rasterizes glyphs with stb_truetype and reads the bundled DejaVu faces.
target_include_directories(lsp_domain SYSTEM PRIVATE ${stb_SOURCE_DIR})
target_compile_definitions(lsp_domain PRIVATE LSP_FONT_DIR="${CMAKE_SOURCE_DIR}/third_party/fonts")
target_link_libraries(lsp_domain PUBLIC lsp_platform lsp_util)

add_library(lsp_file STATIC
    src/file/codec_registry.cpp
    src/file/codecs/jpeg_decode.cpp
    src/file/codecs/jxl_codec.cpp
    src/file/codecs/stb_codec.cpp
    src/file/codecs/stb_impl.cpp
    src/file/codecs/webp_codec.cpp
    src/file/image_io.cpp
    src/file/native_filesystem.cpp
)
target_include_directories(lsp_file PUBLIC ${CMAKE_SOURCE_DIR}/src)
target_include_directories(lsp_file SYSTEM PRIVATE ${stb_SOURCE_DIR})
target_link_libraries(lsp_file PUBLIC lsp_domain lsp_platform lsp_util)
target_link_libraries(lsp_file PRIVATE turbojpeg_static webp webpdemux jxl jxl_cms)

add_library(lsp_store STATIC
    src/store/store_sqlite.cpp
    src/store/window_settings.cpp
)
target_include_directories(lsp_store PUBLIC ${CMAKE_SOURCE_DIR}/src)
target_link_libraries(lsp_store PUBLIC lsp_domain lsp_platform lsp_util)
target_link_libraries(lsp_store PRIVATE sqlite3)

add_library(lsp_engine STATIC
    src/engine/cpu/brush_engine.cpp
    src/engine/cpu/cpu_engine.cpp
    src/engine/gl/gl_api.cpp
    src/engine/gl/gl_art.cpp
    src/engine/gl/gl_context.cpp
    src/engine/gl/gl_display.cpp
    src/engine/gl/gl_engine.cpp
    src/engine/gl/gl_fill.cpp
    src/engine/gl/gl_program.cpp
    src/engine/gl/gl_strokes.cpp
    src/engine/gl/gl_texture.cpp
    src/engine/host.cpp
    src/engine/registry.cpp
)
target_include_directories(lsp_engine PUBLIC ${CMAKE_SOURCE_DIR}/src)
target_link_libraries(lsp_engine PUBLIC lsp_domain lsp_util)
if(WIN32)
    target_sources(lsp_engine PRIVATE src/engine/gl/platform/gl_context_wgl.cpp)
    target_link_libraries(lsp_engine PRIVATE opengl32)
else()
    target_sources(lsp_engine PRIVATE src/engine/gl/platform/gl_context_egl.cpp)
    target_link_libraries(lsp_engine PRIVATE ${CMAKE_DL_LIBS})
endif()

add_library(lsp_render_cache STATIC
    src/render/preview_cache.cpp
    src/render/tile_resample.cpp
)
target_include_directories(lsp_render_cache PUBLIC ${CMAKE_SOURCE_DIR}/src)
target_link_libraries(lsp_render_cache PUBLIC lsp_domain lsp_util Threads::Threads)

add_library(lsp_app STATIC
    src/app/app_controller.cpp
    src/app/command_line.cpp
    src/app/document_service.cpp
    src/app/input_router.cpp
    src/app/runtime_options.cpp
    src/app/stroke_worker.cpp
    src/app/system_info.cpp
)
target_include_directories(lsp_app PUBLIC ${CMAKE_SOURCE_DIR}/src)
target_link_libraries(lsp_app PUBLIC lsp_domain lsp_engine lsp_file lsp_platform lsp_util)

add_library(lsp_core INTERFACE)
target_link_libraries(lsp_core INTERFACE
    lsp_app
    lsp_render_cache
    lsp_engine
    lsp_store
    lsp_file
    lsp_domain
    lsp_platform
    lsp_util
)

add_executable(ls_paint
    src/main.cpp
    src/render/canvas_presenter.cpp
    src/render/direct_canvas.cpp
    src/render/slint_bridge.cpp
    src/ui/color_dialog.cpp
    src/ui/cursor_overlay.cpp
    src/ui/dialogs.cpp
    src/ui/file_picker.cpp
    src/ui/messages.cpp
    src/ui/selection_overlay.cpp
    src/ui/settings_sync.cpp
    src/ui/shortcuts.cpp
    src/ui/text_overlay.cpp
    src/ui/ui_state.cpp
)
target_include_directories(ls_paint PRIVATE ${CMAKE_SOURCE_DIR}/src)
target_link_libraries(ls_paint PRIVATE lsp_core Slint::Slint Threads::Threads)
# GCC's overflow analysis misfires on the atomics in Slint's generated item-tree code.
if(CMAKE_CXX_COMPILER_ID STREQUAL "GNU")
    target_compile_options(ls_paint PRIVATE -Wno-stringop-overflow)
endif()
# Slint pulls in fontconfig, whose pkg-config file does not list freetype on
# every distribution. Modern linkers do not follow a dependency's own DSOs, so
# link freetype explicitly where fontconfig is used.
if(UNIX AND NOT APPLE)
    find_package(Freetype REQUIRED)
    target_link_libraries(ls_paint PRIVATE Freetype::Freetype)
endif()
# Keep scale overrides at runtime, not frozen into separately generated windows.
list(APPEND SLINT_COMPILER_ENV_VARS --unset=SLINT_SCALE_FACTOR)
# The translations of the interface are compiled into the program, one
# lang/<locale>/LC_MESSAGES/ls_paint.po for each language.
set_property(TARGET ls_paint PROPERTY SLINT_BUNDLE_TRANSLATIONS ${CMAKE_SOURCE_DIR}/lang)
# The catalogs carry no context for the ordinary strings, only for the few that
# share a message id (the File menu's underlined letters). Keep the compiler
# from looking them up under a component-name context.
set_property(TARGET ls_paint PROPERTY SLINT_NO_DEFAULT_TRANSLATION_CONTEXT TRUE)
slint_target_sources(ls_paint ui/appwindow.slint EDITION 1.19)
# The two dialogs are real windows, shown from the application code. Each is
# compiled in its own namespace: the files they share with the ribbon would
# otherwise put the same symbols in the generated code twice.
slint_target_sources(ls_paint ui/dialogs/edit-colors-window.slint NAMESPACE lsp_colors EDITION 1.19)
slint_target_sources(ls_paint ui/dialogs/about-window.slint NAMESPACE lsp_about EDITION 1.19)
slint_target_sources(ls_paint ui/dialogs/confirm-dialog.slint NAMESPACE lsp_confirm EDITION 1.19)
slint_target_sources(ls_paint ui/dialogs/message-dialog.slint NAMESPACE lsp_message EDITION 1.19)
slint_target_sources(ls_paint ui/dialogs/image-properties-dialog.slint NAMESPACE lsp_properties EDITION 1.19)
slint_target_sources(ls_paint ui/dialogs/resize-dialog.slint NAMESPACE lsp_resize EDITION 1.19)
slint_target_sources(ls_paint ui/dialogs/settings-window.slint NAMESPACE lsp_settings EDITION 1.19)

if(WIN32)
    target_sources(ls_paint PRIVATE icons/ls_paint.rc src/platform/entry_win.cpp)
    # The resource names the icon from the project root, which the resource
    # compiler only finds on the include path.
    target_include_directories(ls_paint PRIVATE ${CMAKE_SOURCE_DIR})
    # The window is the whole user interface, so the program must start without
    # a console window beside it.
    set_target_properties(ls_paint PROPERTIES WIN32_EXECUTABLE TRUE)
    if(MSVC AND NOT CMAKE_CXX_COMPILER_FRONTEND_VARIANT STREQUAL "GNU")
        target_link_options(ls_paint PRIVATE /SUBSYSTEM:WINDOWS)
    elseif(NOT MSVC)
        target_link_options(ls_paint PRIVATE -mwindows)
    endif()
endif()

set(_lsp_compiled_targets
    lsp_util
    lsp_platform
    lsp_domain
    lsp_file
    lsp_store
    lsp_engine
    lsp_render_cache
    lsp_app
    ls_paint
)
set_property(TARGET ${_lsp_compiled_targets} PROPERTY UNITY_BUILD OFF)

if(LSP_ENABLE_LTO)
    include(CheckIPOSupported)
    check_ipo_supported(RESULT _lsp_ipo_cxx OUTPUT _lsp_ipo_cxx_error LANGUAGES CXX)
    if(_lsp_ipo_cxx)
        set_property(TARGET ${_lsp_compiled_targets} PROPERTY INTERPROCEDURAL_OPTIMIZATION_RELEASE TRUE)
    endif()
    check_ipo_supported(RESULT _lsp_ipo_c OUTPUT _lsp_ipo_c_error LANGUAGES C)
    if(_lsp_ipo_c)
        set_property(TARGET sqlite3 PROPERTY INTERPROCEDURAL_OPTIMIZATION_RELEASE TRUE)
    endif()
endif()

if(LSP_ENABLE_PCH)
    foreach(target lsp_domain lsp_file lsp_store lsp_engine lsp_render_cache lsp_app ls_paint)
        target_precompile_headers(${target} PRIVATE
            <algorithm>
            <cmath>
            <cstddef>
            <cstdint>
            <memory>
            <span>
            <string>
            <string_view>
            <vector>
            "src/util/types.hpp"
            "src/util/math.hpp"
            "src/util/geometry.hpp"
            "src/core/limits.hpp"
            "src/core/pixel_buffer.hpp"
        )
    endforeach()
endif()

if(MSVC AND NOT CMAKE_CXX_COMPILER_FRONTEND_VARIANT STREQUAL "GNU")
    foreach(target ${_lsp_compiled_targets})
        # Source and string literals are UTF-8, which the path conversions assume.
        target_compile_options(${target} PRIVATE /W4 /utf-8)
    endforeach()
    target_link_options(ls_paint PRIVATE $<$<CONFIG:Release>:/OPT:REF> $<$<CONFIG:Release>:/OPT:ICF>)
else()
    foreach(target ${_lsp_compiled_targets})
        target_compile_options(${target} PRIVATE
            -Wall
            -Wextra
            $<$<CONFIG:Release>:-ffunction-sections>
            $<$<CONFIG:Release>:-fdata-sections>
        )
    endforeach()
    if(APPLE)
        target_link_options(ls_paint PRIVATE
            $<$<CONFIG:Release>:-Wl,-dead_strip>
            $<$<AND:$<CONFIG:Release>,$<BOOL:${LSP_STRIP_RELEASE}>>:-Wl,-x>
        )
    else()
        target_link_options(ls_paint PRIVATE
            $<$<CONFIG:Release>:-Wl,--gc-sections>
            $<$<AND:$<CONFIG:Release>,$<BOOL:${LSP_STRIP_RELEASE}>>:-Wl,-s>
        )
    endif()
endif()

if (WIN32)
    add_custom_command(TARGET ls_paint POST_BUILD COMMAND ${CMAKE_COMMAND} -E copy $<TARGET_RUNTIME_DLLS:ls_paint> $<TARGET_FILE_DIR:ls_paint> COMMAND_EXPAND_LISTS)
endif()

include(CTest)
if(BUILD_TESTING)
    # The tests build on their own, so the default build produces only the
    # application; `check` builds the test executables and runs them.
    add_subdirectory(tests EXCLUDE_FROM_ALL)
    add_custom_target(check
        COMMAND ${CMAKE_CTEST_COMMAND} --output-on-failure
        DEPENDS ${LSP_TEST_TARGETS}
        USES_TERMINAL
    )
endif()

include(GNUInstallDirs)

# A desktop entry points at the binary and its icon by name, so all three are
# installed together. The installed binary finds Slint and clip through the
# library directory beside it, which the build-tree rpath does not cover.
set_target_properties(ls_paint PROPERTIES INSTALL_RPATH "$ORIGIN/../${CMAKE_INSTALL_LIBDIR}")
install(TARGETS ls_paint RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
install(FILES $<TARGET_FILE:clip> DESTINATION ${CMAKE_INSTALL_LIBDIR})
install(DIRECTORY third_party/fonts/ DESTINATION ${CMAKE_INSTALL_DATADIR}/ls-paint/fonts FILES_MATCHING PATTERN "*.ttf" PATTERN "LICENSE.txt")
install(FILES ls_paint.desktop DESTINATION ${CMAKE_INSTALL_DATADIR}/applications)
install(FILES icons/ls_paint.png DESTINATION ${CMAKE_INSTALL_DATADIR}/icons/hicolor/256x256/apps)
