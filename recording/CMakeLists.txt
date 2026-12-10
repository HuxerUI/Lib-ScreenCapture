huxerui_add_library(huxerui_desktoprecording SOURCES src/recording.cpp src/recording_audio.cpp src/recording_video.cpp)
add_library(HuxerUI::DesktopRecording ALIAS huxerui_desktoprecording)

huxerui_use_library(huxerui_desktoprecording PUBLIC TARGET HuxerUI::DesktopCapture)

if (TARGET HuxerUI::Media)
    huxerui_use_library(huxerui_desktoprecording TARGET HuxerUI::Media)
else ()
    huxerui_use_library(huxerui_desktoprecording
        TARGET HuxerUI::Media
        URL "https://github.com/HuxerUI/Lib-Media.git"
        COMMIT "f92310ad291ca9afc906bcb4c9108a9af92c1d61"
    )
endif ()

if (TARGET HuxerUI::AudioCapture)
    huxerui_use_library(huxerui_desktoprecording PUBLIC TARGET HuxerUI::AudioCapture)
elseif (EXISTS "${CMAKE_CURRENT_LIST_DIR}/../../Lib-AudioCapture/CMakeLists.txt")
    huxerui_use_library(huxerui_desktoprecording PUBLIC
        TARGET HuxerUI::AudioCapture
        PATH "${CMAKE_CURRENT_LIST_DIR}/../../Lib-AudioCapture"
    )
else ()
    huxerui_use_library(huxerui_desktoprecording PUBLIC
        TARGET HuxerUI::AudioCapture
        URL "https://github.com/HuxerUI/Lib-AudioCapture.git"
        COMMIT "94a5962c56ba1adbb6bebb1ab4bceb1e090627bc"
    )
endif ()

if (HUXERUI_LIBRARY_GRAPH_ONLY)
    return()
endif ()

target_include_directories(huxerui_desktoprecording PRIVATE "${CMAKE_CURRENT_LIST_DIR}/../src" src)
target_compile_features(huxerui_desktoprecording PUBLIC cxx_std_20)
target_link_libraries(huxerui_desktoprecording PRIVATE Threads::Threads)

if (WIN32)
    target_sources(huxerui_desktoprecording PRIVATE src/system_audio_windows.cpp)
    target_compile_definitions(huxerui_desktoprecording PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
    target_link_libraries(huxerui_desktoprecording PRIVATE ole32)
elseif (CMAKE_SYSTEM_NAME STREQUAL "Linux")
    pkg_check_modules(RECORDING_PULSE REQUIRED IMPORTED_TARGET libpulse)
    target_sources(huxerui_desktoprecording PRIVATE src/system_audio_linux.cpp)
    target_link_libraries(huxerui_desktoprecording PRIVATE PkgConfig::RECORDING_PULSE)
else ()
    target_sources(huxerui_desktoprecording PRIVATE src/system_audio_unavailable.cpp)
    target_link_libraries(huxerui_desktoprecording PRIVATE "-framework CoreMedia")
endif ()
