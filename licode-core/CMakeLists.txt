# SPDX-License-Identifier: GPL-3.0-or-later
# SPDX-FileCopyrightText: 2026 Licode contributors

add_library(licode-core STATIC
    exitcode.h
    permissionmode.cpp permissionmode.h
    effort.cpp effort.h
    events.cpp events.h
    redactor.cpp redactor.h
    privatefiles.cpp privatefiles.h
    childprocess.cpp childprocess.h
    config.cpp config.h
    discovery.cpp discovery.h
    project.cpp project.h
    sessioncontext.cpp sessioncontext.h
    sessionstore.cpp sessionstore.h
    runtimeenvironment.cpp runtimeenvironment.h
    claude/claudeversion.cpp claude/claudeversion.h
    claude/claudetranslator.cpp claude/claudetranslator.h
    claude/claudeoutcome.cpp claude/claudeoutcome.h
    claude/claudeheadlessrun.cpp claude/claudeheadlessrun.h
    claude/claudeprobe.cpp claude/claudeprobe.h
    claude/claudelaunch.h
    runtimelaunch.cpp runtimelaunch.h
    runtimeversion.cpp runtimeversion.h
    agentsession.cpp agentsession.h
    claude/claudesession.cpp claude/claudesession.h
    claude/claudechoices.cpp claude/claudechoices.h
    codex/codexversion.cpp codex/codexversion.h
    codex/codexprotocol.h
    codex/codexprobe.cpp codex/codexprobe.h
    codex/codexhome.cpp codex/codexhome.h
    codex/codexsession.cpp codex/codexsession.h
    openai/openaicompatclient.cpp openai/openaicompatclient.h
    openai/openterminalexecutor.cpp openai/openterminalexecutor.h
    openai/openaicompatession.cpp openai/openaicompatession.h
    openai/geminiusagetracker.cpp openai/geminiusagetracker.h
    local/ollamamanager.cpp local/ollamamanager.h
    local/modelparams.cpp local/modelparams.h
    skillsstore.cpp skillsstore.h
    import/runtimestores.cpp import/runtimestores.h
    diff/gitreader.cpp diff/gitreader.h
    diff/textdiff.cpp diff/textdiff.h
    diff/workspacesnapshot.cpp diff/workspacesnapshot.h
    diff/diffjson.cpp diff/diffjson.h
)
target_include_directories(licode-core PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(licode-core PUBLIC Qt6::Core Qt6::Network)
