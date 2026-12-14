// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 Licode contributors

#pragma once

#include "permissionmode.h"

#include <QString>
#include <QStringList>

namespace licode::cli {

enum class OutputFormat { Text, Json, StreamJson };

struct Request {
    enum class Kind { Help, Version, Doctor, Print, Interactive };
    Kind kind = Kind::Help;

    QString prompt;                 // -p value
    QString directory;              // -C value, empty for the current directory
    QString model;
    PermissionMode mode = PermissionMode::Manual; // headless default on every invocation
    OutputFormat format = OutputFormat::Text;
    bool doctorJson = false;

    QString error; // non-empty: invalid arguments, exit 2
};

// Parses arguments (without argv[0]). Options are parsed before positional
// text; the value of -p is always a prompt, even when it starts with '-'.
// A first argument of "doctor" selects the doctor subcommand.
Request parseArguments(const QStringList &args);

QString usageText();

} // namespace licode::cli
