// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 Licode contributors

#pragma once

#include <QJsonObject>
#include <QString>

namespace licode::cli {

// stdout carries only the selected output format; everything else goes to
// stderr. Diagnostics are redacted before they are written.
void writeStdout(const QByteArray &bytes);
void writeJsonLine(const QJsonObject &object);
void diagnostic(const QString &message);          // "licode: message"
void diagnosticRaw(const QString &text);           // written as is, redacted

// "~" for the home directory, for readable diagnostics.
QString tildePath(const QString &path);

} // namespace licode::cli
