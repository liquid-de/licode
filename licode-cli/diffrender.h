// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 Licode contributors

#pragma once

#include "diff/workspacesnapshot.h"

#include <QStringList>

namespace licode::cli {

// Styled terminal rows for the diff views (`/diff`).

// The overview: one numbered row per file with its status and line
// counts, or the reason it has none; view-wide notes; how to expand.
QStringList renderDiffOverview(const DiffView &view, int width);

// One file: header and hunks with before-and-after lines.
QStringList renderFileDiff(const FileChange &file, int width);

} // namespace licode::cli
