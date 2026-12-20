# SPDX-License-Identifier: GPL-3.0-or-later
# SPDX-FileCopyrightText: 2026 Licode contributors

# licode-desktop: an Electron app (TypeScript) that talks to `licode
# app-server`. npm installs the build tools (TypeScript, esbuild and
# Electron's type definitions, with install scripts disabled); esbuild
# bundles the app; the system's Electron runs it. Nothing here links Qt.

find_program(NODE_EXECUTABLE node REQUIRED)
find_program(NPM_EXECUTABLE npm REQUIRED)

# Arch's `electron` package provides /usr/bin/electron; the versioned
# packages (electron44, ...) provide electronNN. -DLICODE_ELECTRON=PATH
# picks one explicitly.
find_program(LICODE_ELECTRON NAMES electron DOC "Electron executable that runs licode-desktop")
if(NOT LICODE_ELECTRON)
    file(GLOB _electron_candidates /usr/bin/electron[0-9]*)
    list(SORT _electron_candidates COMPARE NATURAL ORDER DESCENDING)
    list(GET _electron_candidates 0 _electron_newest)
    if(_electron_newest)
        set(LICODE_ELECTRON "${_electron_newest}" CACHE FILEPATH "Electron executable that runs licode-desktop" FORCE)
    endif()
endif()
if(NOT LICODE_ELECTRON)
    message(FATAL_ERROR "Electron was not found: install Arch's electron package, set -DLICODE_ELECTRON=PATH, "
                        "or configure with -DBUILD_DESKTOP=OFF")
endif()
message(STATUS "licode-desktop runs with ${LICODE_ELECTRON}")

set(DESKTOP_SRC ${CMAKE_CURRENT_SOURCE_DIR})
set(LICODE_DESKTOP_BUILD_APP_DIR ${CMAKE_CURRENT_BINARY_DIR}/app CACHE INTERNAL "")
set(LICODE_DESKTOP_E18_DIR ${CMAKE_CURRENT_BINARY_DIR}/e18 CACHE INTERNAL "")
set(npm_stamp ${CMAKE_CURRENT_BINARY_DIR}/npm-ci.stamp)

add_custom_command(
    OUTPUT ${npm_stamp}
    COMMAND ${CMAKE_COMMAND} -E env ELECTRON_SKIP_BINARY_DOWNLOAD=1
            ${NPM_EXECUTABLE} ci --ignore-scripts --no-audit --no-fund
    COMMAND ${CMAKE_COMMAND} -E touch ${npm_stamp}
    WORKING_DIRECTORY ${DESKTOP_SRC}
    DEPENDS ${DESKTOP_SRC}/package.json ${DESKTOP_SRC}/package-lock.json
    COMMENT "licode-desktop: npm ci (build tools only, no install scripts)"
    VERBATIM)

file(GLOB_RECURSE desktop_sources CONFIGURE_DEPENDS
    ${DESKTOP_SRC}/src/*.ts ${DESKTOP_SRC}/src/*.html ${DESKTOP_SRC}/src/*.css ${DESKTOP_SRC}/src/*.svg ${DESKTOP_SRC}/src/*.png ${DESKTOP_SRC}/test/*.ts)
add_custom_command(
    OUTPUT ${LICODE_DESKTOP_BUILD_APP_DIR}/main.js ${LICODE_DESKTOP_BUILD_APP_DIR}/preload.js
           ${LICODE_DESKTOP_BUILD_APP_DIR}/renderer/app.js ${LICODE_DESKTOP_E18_DIR}/main.js
    COMMAND ${NODE_EXECUTABLE} node_modules/typescript/bin/tsc -p tsconfig.json --noEmit
    COMMAND ${NODE_EXECUTABLE} scripts/build.mjs --out ${LICODE_DESKTOP_BUILD_APP_DIR} --test-out ${LICODE_DESKTOP_E18_DIR}
    WORKING_DIRECTORY ${DESKTOP_SRC}
    DEPENDS ${npm_stamp} ${desktop_sources} ${DESKTOP_SRC}/scripts/build.mjs ${DESKTOP_SRC}/tsconfig.json
            ${CMAKE_SOURCE_DIR}/LICENSE ${DESKTOP_SRC}/third-party/lobe-icons.LICENSE
    COMMENT "licode-desktop: type check and bundle"
    VERBATIM)

# build/bin/licode-desktop: runs the bundle from the build tree with the
# licode built next to it.
set(LICODE_BIN "$<TARGET_FILE:licode>")
set(LICODE_DESKTOP_APP_DIR "${LICODE_DESKTOP_BUILD_APP_DIR}")
configure_file(licode-desktop.in ${CMAKE_CURRENT_BINARY_DIR}/licode-desktop.build.in @ONLY)
file(GENERATE OUTPUT $<TARGET_FILE_DIR:licode>/licode-desktop
     INPUT ${CMAKE_CURRENT_BINARY_DIR}/licode-desktop.build.in
     FILE_PERMISSIONS OWNER_READ OWNER_WRITE OWNER_EXECUTE GROUP_READ GROUP_EXECUTE WORLD_READ WORLD_EXECUTE)

# The installed launcher: the bundle under lib/licode-desktop, licode in bin.
set(LICODE_BIN "${CMAKE_INSTALL_PREFIX}/${KDE_INSTALL_BINDIR}/licode")
set(LICODE_DESKTOP_APP_DIR "${CMAKE_INSTALL_PREFIX}/${KDE_INSTALL_LIBDIR}/licode-desktop")
configure_file(licode-desktop.in ${CMAKE_CURRENT_BINARY_DIR}/licode-desktop.install @ONLY)

add_custom_target(licode-desktop ALL
    DEPENDS ${LICODE_DESKTOP_BUILD_APP_DIR}/main.js ${LICODE_DESKTOP_BUILD_APP_DIR}/preload.js
            ${LICODE_DESKTOP_BUILD_APP_DIR}/renderer/app.js licode
    SOURCES package.json tsconfig.json licode-desktop.in)

# A separate install component: cmake --install build --component desktop
install(DIRECTORY ${LICODE_DESKTOP_BUILD_APP_DIR}/ DESTINATION ${KDE_INSTALL_LIBDIR}/licode-desktop COMPONENT desktop)
install(PROGRAMS ${CMAKE_CURRENT_BINARY_DIR}/licode-desktop.install DESTINATION ${KDE_INSTALL_BINDIR}
        RENAME licode-desktop COMPONENT desktop)
install(FILES ${CMAKE_SOURCE_DIR}/data/org.kde.licode.desktop DESTINATION ${KDE_INSTALL_APPDIR} COMPONENT desktop)
install(FILES ${CMAKE_SOURCE_DIR}/data/org.kde.licode.svg DESTINATION ${KDE_INSTALL_ICONDIR}/hicolor/scalable/apps COMPONENT desktop)
