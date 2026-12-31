cmake_minimum_required(VERSION 3.16)
project(Zero VERSION 0.1.2 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# ==============================================================================
# Platform Sources
# ==============================================================================
set(CORE_SOURCES
    src/platform/platform_defs.h
    src/platform/app_scanner.h
    src/platform/process_engine.h
    src/platform/process_engine.cpp
    src/platform/leftover_cleaner.h
)

if(WIN32)
    set(PLATFORM_SOURCES
        src/platform/windows/win_platform.cpp
        src/app_manager.cpp
        src/process_manager.cpp
        src/cleaner.cpp
    )
    # Win32 Native Standalone Executable
    add_executable(Zero WIN32
        src/main.cpp
        src/app_manager.cpp
        src/cleaner.cpp
        src/process_manager.cpp
        src/ui_scan_dlg.cpp
        src/ui_leftovers_dlg.cpp
        src/updater.cpp
        src/app.rc
    )
    target_compile_definitions(Zero PRIVATE UNICODE _UNICODE WIN32_LEAN_AND_MEAN)
    target_link_libraries(Zero PRIVATE
        comctl32 comdlg32 shell32 shlwapi ole32 dwmapi uxtheme gdiplus psapi version iphlpapi wininet bcrypt ws2_32
    )
    if(MSVC)
        target_compile_options(Zero PRIVATE /MT /W3 /O2 /permissive- /EHsc /utf-8 /GS /guard:cf /Gy)
        target_link_options(Zero PRIVATE /DYNAMICBASE /HIGHENTROPYVA /NXCOMPAT /OPT:REF /OPT:ICF /GUARD:CF)
    elseif(MINGW)
        target_compile_options(Zero PRIVATE -O2 -ffunction-sections -fdata-sections -D_FORTIFY_SOURCE=2)
        target_link_options(Zero PRIVATE -static -Wl,--dynamicbase -Wl,--high-entropy-va -Wl,--nxcompat -Wl,--gc-sections -s)
    endif()

elseif(APPLE)
    set(PLATFORM_SOURCES
        src/platform/macos/mac_app_scanner.cpp
        src/platform/macos/mac_process_engine.cpp
        src/platform/macos/mac_cleaner.cpp
    )
    find_library(LIB_LIBPROC proc)
    find_library(FW_COCOA Cocoa)
    find_library(FW_IOKIT IOKit)
    find_library(FW_COREFOUNDATION CoreFoundation)

elseif(UNIX)
    set(PLATFORM_SOURCES
        src/platform/linux/linux_app_scanner.cpp
        src/platform/linux/linux_process_engine.cpp
        src/platform/linux/linux_cleaner.cpp
    )
endif()

# ==============================================================================
# Cross-Platform Qt 6 / Qt 5 Target (Linux, macOS, Windows)
# ==============================================================================
find_package(Qt6 COMPONENTS Widgets Core Gui Network QUIET)
if(NOT Qt6_FOUND)
    find_package(Qt5 COMPONENTS Widgets Core Gui Network QUIET)
endif()

if(Qt6_FOUND OR Qt5_FOUND)
    message(STATUS "Found Qt: Building Cross-Platform Zero UI")
    set(CMAKE_AUTOMOC ON)
    set(CMAKE_AUTORCC ON)
    set(CMAKE_AUTOUIC ON)

    # Cross-Platform Qt UI Sources
    file(GLOB_RECURSE QT_SOURCES src/ui/qt/*.cpp src/ui/qt/*.h)
    set(QT_RESOURCES src/ui/qt/resources.qrc)

    if(QT_SOURCES)
        add_executable(Zero-CrossPlatform
            ${CORE_SOURCES}
            ${PLATFORM_SOURCES}
            ${QT_SOURCES}
            ${QT_RESOURCES}
        )

        if(Qt6_FOUND)
            target_link_libraries(Zero-CrossPlatform PRIVATE Qt6::Widgets Qt6::Core Qt6::Gui Qt6::Network)
        else()
            target_link_libraries(Zero-CrossPlatform PRIVATE Qt5::Widgets Qt5::Core Qt5::Gui Qt5::Network)
        endif()

        if(WIN32)
            target_link_libraries(Zero-CrossPlatform PRIVATE
                comctl32 comdlg32 shell32 shlwapi ole32 dwmapi uxtheme gdiplus psapi version iphlpapi wininet bcrypt ws2_32
            )
            set_target_properties(Zero-CrossPlatform PROPERTIES
                WIN32_EXECUTABLE TRUE
            )
        elseif(APPLE)
            target_link_libraries(Zero-CrossPlatform PRIVATE ${LIB_LIBPROC} ${FW_COCOA} ${FW_IOKIT} ${FW_COREFOUNDATION})
            set(MACOS_ICON_FILE "${CMAKE_CURRENT_SOURCE_DIR}/src/platform/macos/Zero.icns")
            if(EXISTS "${MACOS_ICON_FILE}")
                target_sources(Zero-CrossPlatform PRIVATE "${MACOS_ICON_FILE}")
                set_source_files_properties("${MACOS_ICON_FILE}" PROPERTIES
                    MACOSX_PACKAGE_LOCATION "Resources"
                )
            endif()
            set_target_properties(Zero-CrossPlatform PROPERTIES
                OUTPUT_NAME "Zero"
                MACOSX_BUNDLE TRUE
                MACOSX_BUNDLE_BUNDLE_NAME "Zero"
                MACOSX_BUNDLE_BUNDLE_IDENTIFIER "com.zero.uninstaller"
                MACOSX_BUNDLE_ICON_FILE "Zero.icns"
                MACOSX_BUNDLE_SHORT_VERSION_STRING "0.1.2"
                MACOSX_BUNDLE_BUNDLE_VERSION "0.1.2.0"
                MACOSX_BUNDLE_COPYRIGHT "Copyright (C) 2027 Hamza Bellouch. All rights reserved."
                MACOSX_BUNDLE_INFO_PLIST "${CMAKE_CURRENT_SOURCE_DIR}/src/platform/macos/Info.plist.in"
            )
            install(FILES "${CMAKE_CURRENT_SOURCE_DIR}/src/app.png"
                DESTINATION "Zero.app/Contents/Resources"
                RENAME "app.png"
            )
        elseif(UNIX)
            set_target_properties(Zero-CrossPlatform PROPERTIES
                OUTPUT_NAME "Zero"
            )
            install(FILES "${CMAKE_CURRENT_SOURCE_DIR}/src/platform/linux/zero.desktop"
                DESTINATION share/applications
            )
            install(FILES "${CMAKE_CURRENT_SOURCE_DIR}/src/platform/linux/com.zero.uninstaller.metainfo.xml"
                DESTINATION share/metainfo
            )
            install(FILES "${CMAKE_CURRENT_SOURCE_DIR}/src/app.png"
                DESTINATION share/icons/hicolor/512x512/apps
                RENAME "zero.png"
            )
        endif()

        install(TARGETS Zero-CrossPlatform
            BUNDLE DESTINATION .
            RUNTIME DESTINATION bin
        )
    endif()
endif()

# ==============================================================================
# Packaging Configuration (AppImage for Linux, DMG for macOS, Portable for Win)
# ==============================================================================
set(CPACK_PACKAGE_NAME "Zero")
set(CPACK_PACKAGE_VENDOR "Hamza Bellouch")
set(CPACK_PACKAGE_CONTACT "hamzabellouchcontact@gmail.com")
set(CPACK_PACKAGE_VERSION "0.1.2")
set(CPACK_PACKAGE_DESCRIPTION_SUMMARY "Fast, lightweight standalone uninstaller and leftover cleaner.")

if(APPLE)
    set(CPACK_GENERATOR "DragNDrop")
elseif(UNIX)
    set(CPACK_GENERATOR "TGZ;DEB;RPM")
    set(CPACK_PACKAGING_INSTALL_PREFIX "/usr")
    set(CPACK_DEBIAN_PACKAGE_NAME "zero")
    set(CPACK_DEBIAN_PACKAGE_MAINTAINER "Hamza Bellouch <hamzabellouchcontact@gmail.com>")
    set(CPACK_DEBIAN_PACKAGE_SECTION "utils")
    set(CPACK_DEBIAN_PACKAGE_HOMEPAGE "https://github.com/hamzabellouch/zero")
    set(CPACK_DEBIAN_PACKAGE_SHLIBDEPS ON)
    set(CPACK_DEBIAN_FILE_NAME DEB-DEFAULT)
elseif(WIN32)
    set(CPACK_GENERATOR "ZIP")
endif()

include(CPack)
