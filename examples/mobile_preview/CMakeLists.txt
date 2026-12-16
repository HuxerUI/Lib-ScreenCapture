cmake_minimum_required(VERSION 3.20)

# CMake initializes Apple deployment defaults during the first project() call.
# Explicit settings and toolchains retain ownership of their target platform.
if (CMAKE_HOST_APPLE AND (NOT CMAKE_SYSTEM_NAME OR CMAKE_SYSTEM_NAME STREQUAL "Darwin")
        AND NOT CMAKE_TOOLCHAIN_FILE AND "$ENV{CMAKE_TOOLCHAIN_FILE}" STREQUAL ""
        AND NOT DEFINED CMAKE_OSX_DEPLOYMENT_TARGET AND "$ENV{MACOSX_DEPLOYMENT_TARGET}" STREQUAL "")
    set(CMAKE_OSX_DEPLOYMENT_TARGET "12.0" CACHE STRING "Minimum macOS deployment target")
endif ()

project(mobile_preview VERSION 0.1.0 LANGUAGES NONE)

include("${CMAKE_CURRENT_SOURCE_DIR}/HuxerUIProject.cmake")

huxerui_add_app(mobile_preview
        SOURCES src/app.cpp
        BUNDLE_NAME
            "Mobile Screen Recording"
        BUNDLE_IDENTIFIER
            "org.huxerui.lib.screencapture.mobile.preview"
)
huxerui_add_resources(mobile_preview
        ROOT resources
        NAMESPACE app
)

huxerui_configure_project_app(mobile_preview)

huxerui_use_library(mobile_preview
        TARGET HuxerUI::MobileRecording
        PATH "${CMAKE_CURRENT_SOURCE_DIR}/../..")
