// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 Licode contributors

#pragma once

#include "effort.h"
#include "permissionmode.h"

#include <QString>
#include <QStringList>

#include <optional>

namespace licode::cli {

enum class OutputFormat { Text, Json, StreamJson };

struct Request {
    enum class Kind { Help, Version, Doctor, Print, Interactive, Desktop, AppServer };
    Kind kind = Kind::Help;

    QString prompt;                 // -p value, or the interactive initial prompt
    QString directory;              // -C value or a directory argument; empty: the current directory
    QString model;
    std::optional<ReasoningEffort> effort;
    PermissionMode mode = PermissionMode::Manual; // headless default on every invocation
    OutputFormat format = OutputFormat::Text;
    bool doctorJson = false;

    QString error; // non-empty: invalid arguments, exit 2
};

// Parses arguments (without argv[0]). Options are parsed before positional
// text; the value of -p is always a prompt, even when it starts with '-'.
//
// Interactive invocations resolve positional text in this order
// (docs/PLAN.md, "Interactive terminal"):
//  1. a reserved subcommand ("doctor") as the first argument;
//  2. with -C, every positional argument is the prompt;
//  3. a first argument naming an existing directory opens it, and the rest
//     is the prompt;
//  4. a first argument that looks like a path (starts with "/", "./",
//     "../" or "~/", or is "~", ".", "..") but is not a directory is an
//     error (exit 2), so a typo never becomes a prompt;
//  5. otherwise all positional text is the initial prompt.
// A reserved word anywhere else as the first positional argument ("licode
// --model haiku doctor") is an error, pointing at `licode doctor` and
// `licode -C ./doctor`.
Request parseArguments(const QStringList &args);

QString usageText();

} // namespace licode::cli
