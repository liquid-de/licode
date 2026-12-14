// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 Licode contributors

#pragma once

#include <QList>
#include <QString>
#include <QStringList>

namespace licode {

// Executable discovery (docs/PLAN.md, "Executable discovery"):
// 1. an explicit absolute path from the user's providers.json, or
// 2. the filtered PATH, then ~/.local/bin, ~/.npm-global/bin,
//    /usr/local/bin and /usr/bin, in that order.
// Empty and relative entries are skipped. Candidates inside the project
// (by original or symlink-resolved path) are rejected, and so is an
// override that points into the project. An invalid override is reported
// and never silently replaced by a search result.
struct DiscoveryOptions {
    QString name;               // "claude"
    bool overrideSet = false;
    QString overridePath;
    QStringList pathEntries;    // PATH, split on ':' (empty entries kept so they can be reported)
    QStringList fallbackDirs;
    QStringList projectRoots;

    static DiscoveryOptions defaults(const QString &name, const QStringList &projectRoots,
                                     bool overrideSet = false, const QString &overridePath = {});
};

struct DiscoveryCandidate {
    QString path;      // the directory entry or path considered
    QString rejection; // why it was not used; empty for the chosen candidate
};

struct DiscoveryResult {
    QString path;          // chosen executable, empty when none
    QString resolvedPath;  // symlink-resolved
    QString source;        // "override", "PATH" or "fallback"
    QString overrideError; // set when the user's override is unusable
    QList<DiscoveryCandidate> considered;
    bool found() const { return !path.isEmpty(); }
};

DiscoveryResult discoverExecutable(const DiscoveryOptions &options);

} // namespace licode
