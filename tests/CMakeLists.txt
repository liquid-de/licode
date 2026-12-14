# SPDX-License-Identifier: GPL-3.0-or-later
# SPDX-FileCopyrightText: 2026 Licode contributors

# A fake `claude` that replays recorded or synthetic protocol fixtures.
add_executable(fake-claude fakeclaude.cpp)
target_link_libraries(fake-claude PRIVATE Qt6::Core)

function(licode_add_test name)
    add_executable(${name} ${name}.cpp testutil.h)
    target_link_libraries(${name} PRIVATE licode-cli-lib Qt6::Test)
    target_compile_definitions(${name} PRIVATE
        LICODE_BIN="$<TARGET_FILE:licode>"
        FAKE_CLAUDE_BIN="$<TARGET_FILE:fake-claude>"
        PROTOCOL_DIR="${CMAKE_SOURCE_DIR}/protocol/claude/2.1.346"
        SYNTHETIC_DIR="${CMAKE_CURRENT_SOURCE_DIR}/fixtures")
    add_dependencies(${name} licode fake-claude)
    add_test(NAME ${name} COMMAND ${name})
endfunction()

licode_add_test(test_core)          # events, modes, redaction, versions, outcomes, arguments
licode_add_test(test_claude_parser) # recorded fixtures through the translator
licode_add_test(test_discovery)     # E09
licode_add_test(test_headless)      # E10
licode_add_test(test_privacy)       # E11
licode_add_test(test_session)       # 0.1b: interactive Claude session, several turns
licode_add_test(test_terminal)      # 0.1b: width, wrapping, line editor, keys, screen
licode_add_test(test_diff)          # E13: Session and Working tree diffs
licode_add_test(test_interactive)   # 0.1b + E12: the terminal through a pty against the fake claude

if(BUILD_DESKTOP)
    add_executable(test_desktop test_desktop.cpp testutil.h)
    target_link_libraries(test_desktop PRIVATE licode-desktop-lib licode-cli-lib Qt6::Test)
    target_compile_definitions(test_desktop PRIVATE
        LICODE_BIN="$<TARGET_FILE:licode>"
        FAKE_CLAUDE_BIN="$<TARGET_FILE:fake-claude>"
        PROTOCOL_DIR="${CMAKE_SOURCE_DIR}/protocol/claude/2.1.346"
        SYNTHETIC_DIR="${CMAKE_CURRENT_SOURCE_DIR}/fixtures")
    add_dependencies(test_desktop licode licode-desktop fake-claude)
    add_test(NAME test_desktop COMMAND test_desktop)
    set_tests_properties(test_desktop PROPERTIES ENVIRONMENT "QT_QPA_PLATFORM=offscreen;XDG_CONFIG_HOME=/tmp/licode-test-xdg-config")
endif()
