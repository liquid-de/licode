# SPDX-License-Identifier: GPL-3.0-or-later
# SPDX-FileCopyrightText: 2026 Licode contributors

cmake_minimum_required(VERSION 3.24)
project(licode VERSION 0.1.0 LANGUAGES CXX)

find_package(ECM 6.0 REQUIRED NO_MODULE)
list(APPEND CMAKE_MODULE_PATH ${ECM_MODULE_PATH})
include(KDEInstallDirs)
include(KDECMakeSettings)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_AUTOMOC ON)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)
# KDECMakeSettings puts executables in build/bin and enables testing (BUILD_TESTING).

find_package(Qt6 6.5 REQUIRED COMPONENTS Core)

option(BUILD_DESKTOP "Build the licode-desktop Qt Widgets application" ON)

add_compile_definitions(
    QT_NO_CAST_FROM_ASCII
    QT_NO_CAST_TO_ASCII
    QT_NO_URL_CAST_FROM_STRING
    QT_USE_QSTRINGBUILDER
    LICODE_VERSION="${PROJECT_VERSION}")

if(CMAKE_CXX_COMPILER_ID MATCHES "GNU|Clang")
    add_compile_options(-Wall -Wextra -Wpedantic)
endif()

add_subdirectory(licode-core)
add_subdirectory(licode-cli)

if(BUILD_DESKTOP)
    find_package(Qt6 6.5 REQUIRED COMPONENTS Gui GuiPrivate Widgets Svg ShaderTools)
    find_package(KF6 6.0 REQUIRED COMPONENTS CoreAddons I18n IconThemes DBusAddons WindowSystem Config)
    add_subdirectory(licode-desktop)
    install(FILES data/org.kde.licode.desktop DESTINATION ${KDE_INSTALL_APPDIR})
endif()

if(BUILD_TESTING)
    find_package(Qt6 REQUIRED COMPONENTS Test)
    add_subdirectory(tests)
endif()
