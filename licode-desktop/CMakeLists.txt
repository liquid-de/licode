# SPDX-License-Identifier: GPL-3.0-or-later
# SPDX-FileCopyrightText: 2026 Licode contributors

add_library(licode-desktop-lib STATIC
    theme/icons.cpp theme/icons.h
    theme/theme.cpp theme/theme.h
    window/chrome.cpp window/chrome.h
    window/framelesshelper.cpp window/framelesshelper.h
    window/glasslayer.cpp window/glasslayer.h
    window/toolbararea.cpp window/toolbararea.h
    window/windowbuttons.cpp window/windowbuttons.h
    approvalcard.cpp approvalcard.h
    composerwidget.cpp composerwidget.h
    developerpanel.cpp developerpanel.h
    diffpanel.cpp diffpanel.h
    mainwindow.cpp mainwindow.h
    sessionsidebar.cpp sessionsidebar.h
    sessionview.cpp sessionview.h
    settingsdialog.cpp settingsdialog.h
    transcriptwidget.cpp transcriptwidget.h
    trustdialog.cpp trustdialog.h
    usagedialog.cpp usagedialog.h
)

qt6_add_shaders(licode-desktop-lib "licode_glass_shaders"
    PREFIX "/shaders"
    BASE window
    FILES
        window/glass.vert
        window/glass.frag
)

target_include_directories(licode-desktop-lib PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}
    ${CMAKE_CURRENT_SOURCE_DIR}/window
)
target_compile_definitions(licode-desktop-lib PRIVATE TRANSLATION_DOMAIN="licode")
target_link_libraries(licode-desktop-lib PUBLIC
    licode-core
    Qt6::Widgets
    Qt6::GuiPrivate
    Qt6::Svg
    KF6::CoreAddons
    KF6::I18n
    KF6::IconThemes
    KF6::ConfigCore
    KF6::ConfigGui
    KF6::WindowSystem
)

add_executable(licode-desktop main.cpp)
target_compile_definitions(licode-desktop PRIVATE TRANSLATION_DOMAIN="licode")
target_link_libraries(licode-desktop PRIVATE
    licode-desktop-lib
    KF6::DBusAddons
)

install(TARGETS licode-desktop DESTINATION ${KDE_INSTALL_BINDIR})
