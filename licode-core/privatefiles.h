// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 Licode contributors

#pragma once

#include <QJsonObject>
#include <QString>

namespace licode {

// Private configuration storage (docs/PLAN.md, "Privacy, storage and
// deletion"): directories are created with mode 0700 and files with 0600.
// Reading refuses files another user could have written.
namespace PrivateFiles {

// Creates the directory (and missing parents) with mode 0700. An existing
// directory is accepted only if it is owned by this user and not writable
// by group or others.
bool ensureDirectory(const QString &path, QString *error);

// Writes atomically with mode 0600 into a directory made by ensureDirectory().
bool writeJson(const QString &path, const QJsonObject &object, QString *error);

struct ReadResult {
    bool exists = false;
    bool ok = false;      // exists, private and valid JSON object
    QJsonObject object;
    QString problem;      // why ok is false, when exists
};

// Reads a JSON object. A missing file is not an error (exists == false).
// A file or parent directory that is not owned by this user, or that group
// or others can write, is rejected so its contents never take effect.
ReadResult readJson(const QString &path, qint64 maxBytes = 1024 * 1024);

// Empty when the path is private; otherwise a description of the problem.
QString privacyProblem(const QString &path, bool isDirectory);

} // namespace PrivateFiles

} // namespace licode
