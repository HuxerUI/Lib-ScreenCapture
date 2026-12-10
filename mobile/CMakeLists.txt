if (ANDROID)
    set(mobile_backend platform/android/src/main/cpp/recording.cpp)
elseif (IOS)
    set(mobile_backend platform/ios/src/mobile_recording_ios.mm)
    if (NOT HUXERUI_LIBRARY_GRAPH_ONLY)
        enable_language(OBJCXX)
    endif ()
endif ()

huxerui_add_library(huxerui_mobilerecording SOURCES src/mobile_recording.cpp ${mobile_backend})
add_library(HuxerUI::MobileRecording ALIAS huxerui_mobilerecording)

if (HUXERUI_LIBRARY_GRAPH_ONLY)
    return()
endif ()

target_include_directories(huxerui_mobilerecording PUBLIC
        "$<BUILD_INTERFACE:${CMAKE_CURRENT_SOURCE_DIR}/../include>"
        "$<INSTALL_INTERFACE:include>")
target_include_directories(huxerui_mobilerecording PRIVATE src)
target_compile_features(huxerui_mobilerecording PUBLIC cxx_std_20)

if (ANDROID)
    target_link_libraries(huxerui_mobilerecording PRIVATE android)
else ()
    set_target_properties(huxerui_mobilerecording PROPERTIES
            OBJCXX_STANDARD 20 OBJCXX_STANDARD_REQUIRED YES OBJCXX_EXTENSIONS OFF)
    target_compile_options(huxerui_mobilerecording PRIVATE "$<$<COMPILE_LANGUAGE:OBJCXX>:-fobjc-arc>")
    target_link_libraries(huxerui_mobilerecording PRIVATE
            "-framework AVFoundation" "-framework CoreMedia" "-framework CoreVideo"
            "-framework AudioToolbox" "-framework ReplayKit" "-framework UIKit")
    find_library(HUXERUI_MOBILE_SCREEN_CAPTURE_KIT ScreenCaptureKit)
    if (HUXERUI_MOBILE_SCREEN_CAPTURE_KIT)
        target_compile_definitions(huxerui_mobilerecording PRIVATE HUXERUI_MOBILE_SCREEN_CAPTURE_KIT)
        target_link_libraries(huxerui_mobilerecording PRIVATE "-weak_framework ScreenCaptureKit")
    endif ()
endif ()
