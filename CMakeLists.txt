cmake_minimum_required(VERSION 3.20)
project(Glimpshot VERSION 1.2.0 LANGUAGES CXX)

if(NOT WIN32)
    message(FATAL_ERROR "Glimpshot requires Windows.")
endif()

enable_language(RC)

set(CMAKE_CXX_EXTENSIONS OFF)
if(MSVC)
    set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
endif()

add_library(GlimpshotCore STATIC
    src/annotation.cpp
    src/gif_encoder.cpp
    src/image.cpp
    src/scroll_stitch.cpp
    src/toolbar_layout.cpp
)
target_compile_features(GlimpshotCore PUBLIC cxx_std_20)
target_include_directories(GlimpshotCore PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}/src")
target_compile_definitions(GlimpshotCore PUBLIC
    UNICODE _UNICODE NOMINMAX WIN32_LEAN_AND_MEAN _WIN32_WINNT=0x0A00
)
target_link_libraries(GlimpshotCore PUBLIC user32 gdi32 ole32 windowscodecs msimg32)

add_executable(Glimpshot WIN32
    src/main.cpp
    src/capture_overlay.cpp
    src/gif_capture.cpp
    src/ocr.cpp
    src/ocr_dialog.cpp
    src/pin_window.cpp
    src/save_dialog.cpp
    src/scroll_capture.cpp
    src/toolbar_dialog.cpp
    src/update_check.cpp
    src/glimpshot.rc
)
target_link_libraries(Glimpshot PRIVATE GlimpshotCore shell32 dwmapi comdlg32 comctl32 shcore uuid gdiplus winhttp)

if(MSVC)
    target_compile_options(GlimpshotCore PUBLIC $<$<COMPILE_LANGUAGE:CXX>:/W4;/permissive-;/utf-8;/EHsc>)
    target_link_options(Glimpshot PRIVATE /MANIFEST:NO)
elseif(MINGW)
    target_compile_options(GlimpshotCore PUBLIC $<$<COMPILE_LANGUAGE:CXX>:-Wall;-Wextra;-Wpedantic>)
    target_link_options(Glimpshot PRIVATE -municode)
endif()

include(CTest)
if(BUILD_TESTING)
    add_executable(GlimpshotRenderCheck tests/render_check.cpp)
    target_link_libraries(GlimpshotRenderCheck PRIVATE GlimpshotCore)
    add_test(NAME render_check COMMAND GlimpshotRenderCheck)
    add_executable(GlimpshotScrollCheck tests/scroll_stitch_check.cpp)
    target_link_libraries(GlimpshotScrollCheck PRIVATE GlimpshotCore)
    add_test(NAME scroll_stitch_check COMMAND GlimpshotScrollCheck)
    add_executable(GlimpshotGifCheck tests/gif_encoder_check.cpp)
    target_link_libraries(GlimpshotGifCheck PRIVATE GlimpshotCore)
    add_test(NAME gif_encoder_check COMMAND GlimpshotGifCheck)
    add_executable(GlimpshotToolbarLayoutCheck tests/toolbar_layout_check.cpp)
    target_link_libraries(GlimpshotToolbarLayoutCheck PRIVATE GlimpshotCore)
    add_test(NAME toolbar_layout_check COMMAND GlimpshotToolbarLayoutCheck)
endif()
