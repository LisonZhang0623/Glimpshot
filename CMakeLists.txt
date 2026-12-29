cmake_minimum_required(VERSION 3.20)
project(Glimpshot VERSION 1.3.0 LANGUAGES CXX)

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

add_library(GlimpshotRecording STATIC
    src/recording_audio.cpp
    src/screen_recording.cpp
    src/video_encoder.cpp
)
target_link_libraries(GlimpshotRecording PUBLIC GlimpshotCore mfplat mfreadwrite mfuuid uuid)

add_library(GlimpshotHongXian STATIC
    src/hongxian_channel.cpp
    src/hongxian_tools.cpp
    src/ocr.cpp
)
target_link_libraries(GlimpshotHongXian PUBLIC GlimpshotRecording dwmapi windowsapp)

add_executable(Glimpshot WIN32
    src/main.cpp
    src/capture_overlay.cpp
    src/gif_capture.cpp
    src/hongxian_dialog.cpp
    src/ocr_dialog.cpp
    src/pin_window.cpp
    src/save_dialog.cpp
    src/scroll_capture.cpp
    src/toolbar_dialog.cpp
    src/update_check.cpp
    src/video_capture.cpp
    src/wasapi_endpoint.cpp
    src/glimpshot.rc
)
target_link_libraries(Glimpshot PRIVATE GlimpshotHongXian shell32 dwmapi comdlg32 comctl32 shcore uuid gdiplus winhttp wtsapi32)

option(GLIMPSHOT_BUILD_MCP "Build the optional HongXian stdio helper" OFF)
if(GLIMPSHOT_BUILD_MCP)
    find_program(GO_EXECUTABLE go REQUIRED)
    set(MCP_OUTPUT "${CMAKE_CURRENT_BINARY_DIR}/$<CONFIG>/Glimpshot-MCP.exe")
    add_custom_command(OUTPUT "${MCP_OUTPUT}"
        COMMAND "${CMAKE_COMMAND}" -E env "GOPRIVATE=github.com/LisonZhang0623/HongXian"
                "${GO_EXECUTABLE}" build -mod=readonly -buildvcs=false -trimpath
                -ldflags "-s -w" -o "${MCP_OUTPUT}" .
        WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}/mcp"
        DEPENDS mcp/go.mod mcp/go.sum mcp/main.go mcp/store_windows.go mcp/tools.go
        VERBATIM)
    add_custom_target(GlimpshotMCP DEPENDS "${MCP_OUTPUT}")
    add_dependencies(Glimpshot GlimpshotMCP)
endif()

if(MSVC)
    target_compile_options(GlimpshotCore PUBLIC $<$<COMPILE_LANGUAGE:CXX>:/W4;/permissive-;/utf-8;/EHsc>)
    # Keep screenshots available on editions without the optional media components.
    target_link_options(Glimpshot PRIVATE /MANIFEST:NO /DELAYLOAD:mfplat.dll /DELAYLOAD:mfreadwrite.dll)
    target_link_libraries(Glimpshot PRIVATE delayimp)
elseif(MINGW)
    target_compile_options(GlimpshotCore PUBLIC $<$<COMPILE_LANGUAGE:CXX>:-Wall;-Wextra;-Wpedantic>)
    target_link_options(Glimpshot PRIVATE -municode)
endif()

include(CTest)
if(BUILD_TESTING)
    if(GLIMPSHOT_BUILD_MCP)
        add_executable(GlimpshotHongXianHost tests/hongxian_host.cpp tests/synthetic_audio.cpp)
        target_link_libraries(GlimpshotHongXianHost PRIVATE GlimpshotHongXian)
        add_dependencies(GlimpshotHongXianHost GlimpshotMCP)
        add_test(NAME mcp_check COMMAND "${GO_EXECUTABLE}" test -buildvcs=false -mod=readonly -count=1 -v -timeout 45s ./...
                 WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}/mcp")
        set_tests_properties(mcp_check PROPERTIES ENVIRONMENT "GOPRIVATE=github.com/LisonZhang0623/HongXian;GLIMPSHOT_TEST_HOST=$<TARGET_FILE:GlimpshotHongXianHost>")
    endif()
    add_executable(GlimpshotRenderCheck tests/render_check.cpp)
    target_link_libraries(GlimpshotRenderCheck PRIVATE GlimpshotCore)
    add_test(NAME render_check COMMAND GlimpshotRenderCheck)
    add_executable(GlimpshotScrollCheck tests/scroll_stitch_check.cpp)
    target_link_libraries(GlimpshotScrollCheck PRIVATE GlimpshotCore)
    add_test(NAME scroll_stitch_check COMMAND GlimpshotScrollCheck)
    add_executable(GlimpshotGifCheck tests/gif_encoder_check.cpp)
    target_link_libraries(GlimpshotGifCheck PRIVATE GlimpshotCore)
    add_test(NAME gif_encoder_check COMMAND GlimpshotGifCheck)
    add_executable(GlimpshotVideoCheck tests/video_encoder_check.cpp tests/synthetic_audio.cpp)
    target_link_libraries(GlimpshotVideoCheck PRIVATE GlimpshotRecording)
    add_test(NAME video_encoder_check COMMAND GlimpshotVideoCheck)
    add_executable(GlimpshotToolbarLayoutCheck tests/toolbar_layout_check.cpp)
    target_link_libraries(GlimpshotToolbarLayoutCheck PRIVATE GlimpshotCore)
    add_test(NAME toolbar_layout_check COMMAND GlimpshotToolbarLayoutCheck)
endif()
