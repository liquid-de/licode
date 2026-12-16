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
licode_add_test(test_app_server)    # 0.1c + E18: licode app-server JSON-RPC against the fake claude

if(BUILD_DESKTOP)
    # E18: the Electron hardening of licode-desktop, checked in a real
    # (headless) Electron against licode app-server and the fake claude.
    add_test(NAME test_desktop_e18
             COMMAND sh ${CMAKE_CURRENT_SOURCE_DIR}/run-e18.sh ${LICODE_ELECTRON} ${LICODE_DESKTOP_E18_DIR}
                     ${LICODE_DESKTOP_BUILD_APP_DIR} $<TARGET_FILE:licode> $<TARGET_FILE:fake-claude>
                     ${CMAKE_CURRENT_SOURCE_DIR}/fixtures/synthetic-interactive.jsonl)
    set_tests_properties(test_desktop_e18 PROPERTIES TIMEOUT 120)
endif()
