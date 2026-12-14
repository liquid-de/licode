# SPDX-License-Identifier: GPL-3.0-or-later
# SPDX-FileCopyrightText: 2026 Licode contributors

add_library(licode-cli-lib STATIC
    arguments.cpp arguments.h
    output.cpp output.h
    headless.cpp headless.h
    doctor.cpp doctor.h
)
target_include_directories(licode-cli-lib PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(licode-cli-lib PUBLIC licode-core)

add_executable(licode main.cpp)
target_link_libraries(licode PRIVATE licode-cli-lib)
install(TARGETS licode ${KDE_INSTALL_TARGETS_DEFAULT_ARGS})
