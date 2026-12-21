# SPDX-License-Identifier: GPL-3.0-or-later
# SPDX-FileCopyrightText: 2026 Licode contributors

add_library(licode-cli-lib STATIC
    arguments.cpp arguments.h
    output.cpp output.h
    headless.cpp headless.h
    doctor.cpp doctor.h
    launch.cpp launch.h
    interactive.cpp interactive.h
    appserver.cpp appserver.h
    imagegeneration.cpp imagegeneration.h
    sessionnamer.cpp sessionnamer.h
    importcmd.cpp importcmd.h
    diffrender.cpp diffrender.h
    terminal/textwidth.cpp terminal/textwidth.h
    terminal/lineeditor.cpp terminal/lineeditor.h
    terminal/inputdecoder.cpp terminal/inputdecoder.h
    terminal/commandcompleter.cpp terminal/commandcompleter.h
    terminal/termio.cpp terminal/termio.h
    terminal/screen.cpp terminal/screen.h
)
target_include_directories(licode-cli-lib PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(licode-cli-lib PUBLIC licode-core Qt6::Network)

add_executable(licode main.cpp)
target_link_libraries(licode PRIVATE licode-cli-lib)
install(TARGETS licode ${KDE_INSTALL_TARGETS_DEFAULT_ARGS})
