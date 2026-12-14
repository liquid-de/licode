// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 Licode contributors

#pragma once

#include <QProcessEnvironment>
#include <QStringList>

namespace licode {

struct RuntimeEnvironment {
    QProcessEnvironment environment;
    // Names (never values) of variables that were not passed on and that
    // would change a runtime's provider, credentials or behavior, e.g.
    // ANTHROPIC_API_KEY or NODE_OPTIONS. Shown by `licode doctor`.
    QStringList droppedRuntimeVariables;
    // PATH entries that were left out: empty, relative or inside the project.
    QStringList droppedPathEntries;
};

// The environment every runtime process gets: version and sign-in probes as
// well as runs. It matches the clean environment the Phase 0 evidence was
// recorded with (spikes/lib/licode_spike.py): an allowlist of session
// variables (HOME, USER, LOGNAME, LANG, LANGUAGE, LC_*, TERM, SHELL, TZ,
// XDG_* folders, XDG_RUNTIME_DIR, DBUS_SESSION_BUS_ADDRESS) and nothing
// else. In particular no ANTHROPIC_*, CLAUDE*, provider, proxy or NODE_*
// variable from the launching shell (a project's direnv, for example)
// reaches the runtime.
//
// PATH is the one deliberate difference: the runtime's tools need the
// user's PATH, so it is kept, without empty or relative entries and
// without entries inside the project.
RuntimeEnvironment runtimeEnvironment(const QProcessEnvironment &source, const QStringList &projectRoots);

// runtimeEnvironment() of this process's environment, with no project
// roots: the default for callers that do not pass their own.
QProcessEnvironment defaultRuntimeEnvironment();

// The variables runtimeEnvironment() passes on unchanged.
const QStringList &runtimeEnvironmentAllowlist();

} // namespace licode
