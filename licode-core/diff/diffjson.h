// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 Licode contributors

#pragma once

#include "diff/workspacesnapshot.h"

#include <QJsonObject>

namespace licode {

// A diff view as JSON for graphical clients (`licode app-server`
// `diff/get`). Contents are already redacted by the snapshot. Line counts
// are null when the comparison of that file (or of the view) is incomplete,
// so a client never shows a partial count as a total.
//
// {"name":"Session","available":true,"unavailable_reason":"",
//  "incomplete":false,"notes":[..],"added":N|null,"removed":N|null,
//  "files":[{"path":..,"status":..,"section":..,"old_size":..,"new_size":..,
//            "binary":..,"note":..,"added":N|null,"removed":N|null,
//            "complete":..,"old_missing_newline":..,"new_missing_newline":..,
//            "hunks":[{"old_start":..,"old_count":..,"new_start":..,"new_count":..,
//                      "lines":[[" "|"+"|"-", "text"], ..]}]}]}
QJsonObject diffViewToJson(const DiffView &view);

} // namespace licode
