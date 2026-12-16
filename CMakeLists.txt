cmake_minimum_required(VERSION 3.20)

# CMake initializes Apple deployment defaults during the first project() call.
# Explicit settings and toolchains retain ownership of their target platform.
if (CMAKE_HOST_APPLE AND (NOT CMAKE_SYSTEM_NAME OR CMAKE_SYSTEM_NAME STREQUAL "Darwin")
        AND NOT CMAKE_TOOLCHAIN_FILE AND "$ENV{CMAKE_TOOLCHAIN_FILE}" STREQUAL ""
        AND NOT DEFINED CMAKE_OSX_DEPLOYMENT_TARGET AND "$ENV{MACOSX_DEPLOYMENT_TARGET}" STREQUAL "")
    set(CMAKE_OSX_DEPLOYMENT_TARGET "12.3" CACHE STRING "Minimum macOS deployment target")
endif ()

project(lib_desktop_capture VERSION 0.1.0 LANGUAGES NONE)

include("${CMAKE_CURRENT_SOURCE_DIR}/HuxerUIProject.cmake")

if (ANDROID OR IOS OR HUXERUI_LIBRARY_GRAPH_ONLY)
    add_subdirectory(mobile)
endif ()
if (ANDROID OR IOS)
    return()
endif ()

if (NOT (WIN32 OR (APPLE AND NOT IOS) OR CMAKE_SYSTEM_NAME STREQUAL "Linux"))
    message(FATAL_ERROR "Lib-ScreenCapture supports Windows, macOS, Linux, Android, and iOS")
endif ()

file(GLOB_RECURSE LIBRARY_SOURCE_FILES CONFIGURE_DEPENDS
        "${CMAKE_CURRENT_SOURCE_DIR}/src/*.cpp"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/*.cc"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/*.cxx"
)
if (WIN32)
    file(GLOB_RECURSE LIBRARY_WINDOWS_SOURCE_FILES CONFIGURE_DEPENDS
            "${CMAKE_CURRENT_SOURCE_DIR}/platform/windows/src/*.cpp"
            "${CMAKE_CURRENT_SOURCE_DIR}/platform/windows/src/*.cc"
            "${CMAKE_CURRENT_SOURCE_DIR}/platform/windows/src/*.cxx"
    )
    list(APPEND LIBRARY_SOURCE_FILES ${LIBRARY_WINDOWS_SOURCE_FILES})
endif ()
if (CMAKE_SYSTEM_NAME STREQUAL "Linux")
    file(GLOB_RECURSE LIBRARY_LINUX_SOURCE_FILES CONFIGURE_DEPENDS
            "${CMAKE_CURRENT_SOURCE_DIR}/platform/linux/src/*.cpp"
            "${CMAKE_CURRENT_SOURCE_DIR}/platform/linux/src/*.cc"
            "${CMAKE_CURRENT_SOURCE_DIR}/platform/linux/src/*.cxx"
    )
    list(APPEND LIBRARY_SOURCE_FILES ${LIBRARY_LINUX_SOURCE_FILES})
endif ()
if (APPLE AND NOT IOS)
    file(GLOB_RECURSE LIBRARY_MACOS_SOURCE_FILES CONFIGURE_DEPENDS
            "${CMAKE_CURRENT_SOURCE_DIR}/platform/macos/src/*.cpp"
            "${CMAKE_CURRENT_SOURCE_DIR}/platform/macos/src/*.cc"
            "${CMAKE_CURRENT_SOURCE_DIR}/platform/macos/src/*.cxx"
            "${CMAKE_CURRENT_SOURCE_DIR}/platform/macos/src/*.mm"
    )
    list(APPEND LIBRARY_SOURCE_FILES ${LIBRARY_MACOS_SOURCE_FILES})
elseif (IOS)
    file(GLOB_RECURSE LIBRARY_IOS_SOURCE_FILES CONFIGURE_DEPENDS
            "${CMAKE_CURRENT_SOURCE_DIR}/platform/ios/src/*.cpp"
            "${CMAKE_CURRENT_SOURCE_DIR}/platform/ios/src/*.cc"
            "${CMAKE_CURRENT_SOURCE_DIR}/platform/ios/src/*.cxx"
            "${CMAKE_CURRENT_SOURCE_DIR}/platform/ios/src/*.mm"
    )
    list(APPEND LIBRARY_SOURCE_FILES ${LIBRARY_IOS_SOURCE_FILES})
endif ()

huxerui_add_library(huxerui_desktopcapture
        SOURCES
            ${LIBRARY_SOURCE_FILES}
        PUBLIC_INCLUDES
            "$<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/include>"
            "$<INSTALL_INTERFACE:include>"
)

add_library(HuxerUI::DesktopCapture ALIAS huxerui_desktopcapture)

huxerui_add_resources(huxerui_desktopcapture
        ROOT resources
        NAMESPACE huxerui_desktopcapture
)

option(HUXERUI_DESKTOP_CAPTURE_BUILD_RECORDING "Build the optional desktop recording library" OFF)

if (HUXERUI_LIBRARY_GRAPH_ONLY)
    if (HUXERUI_DESKTOP_CAPTURE_BUILD_RECORDING)
        add_subdirectory(recording)
    endif ()
    return()
endif ()

target_include_directories(huxerui_desktopcapture PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
target_compile_features(huxerui_desktopcapture PUBLIC cxx_std_20)
find_package(Threads REQUIRED)
target_link_libraries(huxerui_desktopcapture PRIVATE Threads::Threads)

if (WIN32)
    target_compile_definitions(huxerui_desktopcapture PRIVATE NOMINMAX WIN32_LEAN_AND_MEAN)
    target_link_libraries(huxerui_desktopcapture PRIVATE d3d11 dwmapi runtimeobject windowsapp)
elseif (APPLE)
    set_target_properties(huxerui_desktopcapture PROPERTIES
            OBJCXX_STANDARD 20 OBJCXX_STANDARD_REQUIRED YES OBJCXX_EXTENSIONS OFF)
    target_compile_options(huxerui_desktopcapture PRIVATE "$<$<COMPILE_LANGUAGE:OBJCXX>:-fobjc-arc>")
    target_link_libraries(huxerui_desktopcapture PRIVATE
            "-framework AppKit" "-framework CoreGraphics" "-framework CoreMedia" "-framework CoreVideo"
            "-weak_framework ScreenCaptureKit")
elseif (CMAKE_SYSTEM_NAME STREQUAL "Linux")
    find_package(PkgConfig REQUIRED)
    pkg_check_modules(CAPTURE_GTK REQUIRED IMPORTED_TARGET gtk4>=4.14)
    pkg_check_modules(CAPTURE_X11 REQUIRED IMPORTED_TARGET xcb xcb-randr xcb-composite)
    pkg_check_modules(CAPTURE_PORTAL REQUIRED IMPORTED_TARGET gio-unix-2.0 libpipewire-0.3)
    target_link_libraries(huxerui_desktopcapture PRIVATE
            PkgConfig::CAPTURE_GTK PkgConfig::CAPTURE_X11 PkgConfig::CAPTURE_PORTAL)
endif ()

if (HUXERUI_DESKTOP_CAPTURE_BUILD_RECORDING)
    add_subdirectory(recording)
endif ()

option(HUXERUI_DESKTOP_CAPTURE_BUILD_EXAMPLE "Build the desktop capture preview and verification program" OFF)
if (HUXERUI_DESKTOP_CAPTURE_BUILD_EXAMPLE)
    add_subdirectory(examples/preview)
    if (WIN32 OR CMAKE_SYSTEM_NAME STREQUAL "Linux")
        add_subdirectory(tests)
    endif ()
endif ()
