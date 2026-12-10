cmake_minimum_required(VERSION 3.20)

project(mobile_preview VERSION 0.1.0 LANGUAGES NONE)

include("${CMAKE_CURRENT_SOURCE_DIR}/HuxerUIProject.cmake")
if (HUXERUI_PROJECT_PLAN_ONLY)
    return()
endif ()

huxerui_add_app(mobile_preview
        SOURCES src/app.cpp
        RESOURCES
            resources
        RESOURCE_NAMESPACE
            app
        ${HUXERUI_APP_RESOURCE_OUTPUT_ARGUMENTS}
        BUNDLE_NAME
            "Mobile Screen Recording"
        BUNDLE_IDENTIFIER
            "org.huxerui.lib.screencapture.mobile.preview"
)

huxerui_configure_project_app(mobile_preview)

huxerui_use_library(mobile_preview
        TARGET HuxerUI::MobileRecording
        PATH "${CMAKE_CURRENT_SOURCE_DIR}/../..")
