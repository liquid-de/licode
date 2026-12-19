// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 Licode contributors

#pragma once

#include "agentsession.h"

#include <QProcessEnvironment>
#include <QString>
#include <QStringList>

namespace licode {

// One version policy for every runtime (docs/design.md, "Version mismatch"):
//  - Verified: a version with recorded evidence;
//  - Unverified: the same major.minor as a verified version, with a higher
//    patch. It runs, with a visible "not verified" notice everywhere;
//  - Refused: any other version (another major or minor, an older patch).
// An unreadable version is refused as well (RuntimeVersionCheck::text empty).
enum class VersionStatus { Verified, Unverified, Refused };

QString versionStatusName(VersionStatus status); // "verified", "unverified", "refused"

// Classifies "MAJOR.MINOR.PATCH" against the verified list.
VersionStatus classifyVersion(int major, int minor, int patch, const QStringList &verified);

struct RuntimeVersionCheck {
    QString text;     // "2.1.346"; empty when the version could not be read
    QString error;    // why it could not be read
    VersionStatus status = VersionStatus::Refused;
    QStringList verified;
    bool runnable() const { return !text.isEmpty() && status != VersionStatus::Refused; }
};

// Runs `<runtime> --version` from a neutral folder with the given environment.
RuntimeVersionCheck checkRuntimeVersion(Runtime runtime, const QString &executable, const QProcessEnvironment &env,
                                        int timeoutMs = 15000);

// "Claude Code 2.1.353 is not verified with Licode 0.1.0 (verified: 2.1.346)".
QString unverifiedVersionNotice(Runtime runtime, const QString &version, const QStringList &verified);

} // namespace licode
