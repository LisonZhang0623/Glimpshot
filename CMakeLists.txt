cmake_minimum_required(VERSION 3.20)
project(Glimpshot VERSION 1.0.0 LANGUAGES CXX)

if(NOT WIN32)
    message(FATAL_ERROR "Glimpshot requires Windows.")
endif()

enable_language(RC)

add_executable(Glimpshot WIN32
    src/main.cpp
    src/image.cpp
    src/capture_overlay.cpp
    src/pin_window.cpp
    src/glimpshot.rc
)

set_target_properties(Glimpshot PROPERTIES CXX_EXTENSIONS OFF)
target_compile_features(Glimpshot PRIVATE cxx_std_20)
target_include_directories(Glimpshot PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
target_compile_definitions(Glimpshot PRIVATE
    UNICODE _UNICODE NOMINMAX WIN32_LEAN_AND_MEAN _WIN32_WINNT=0x0A00
)
target_link_libraries(Glimpshot PRIVATE
    user32 gdi32 shell32 ole32 windowscodecs dwmapi comdlg32 comctl32 uuid
)

if(MSVC)
    set_property(TARGET Glimpshot PROPERTY MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
    target_compile_options(Glimpshot PRIVATE $<$<COMPILE_LANGUAGE:CXX>:/W4;/permissive-;/utf-8;/EHsc>)
    target_link_options(Glimpshot PRIVATE /MANIFEST:NO)
elseif(MINGW)
    target_compile_options(Glimpshot PRIVATE $<$<COMPILE_LANGUAGE:CXX>:-Wall;-Wextra;-Wpedantic>)
    target_link_options(Glimpshot PRIVATE -municode)
endif()
