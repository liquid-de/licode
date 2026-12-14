// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 Licode contributors

#pragma once

#include "exitcode.h"

#include <QJsonObject>
#include <QString>
#include <optional>

namespace licode {

// Everything the classifier may use. It never reads assistant prose.
struct ClaudeOutcomeInput {
    std::optional<QJsonObject> result; // the runtime's `result` message
    bool interruptRequested = false;   // Licode sent an interrupt (Ctrl+C)
    bool startFailed = false;          // the process could not be started
    bool handshakeTimedOut = false;    // no message before the handshake deadline
    bool modeNotPreserved = false;     // the reported mode differs from the requested one
    QString detail;                    // adapter-side detail for the failure above
};

struct ClaudeOutcome {
    ExitCode code = ExitFailure;
    QString status;       // "success", "error" or "interrupted"
    QString errorKind;    // empty on success
    QString errorMessage; // redacted
};

// Maps a structured result to a headless exit code (docs/PLAN.md, "Headless
// CLI behavior"; evidence in docs/capabilities.md):
// - is_error false -> 0, including recovered denials and delivered plans (E05);
// - an interrupt Licode requested that ends with aborted_streaming -> 130 (E05);
// - api_error "no_credential" -> 4 (E04, unauthenticated --bare launch);
// - any other error, or no result at all -> 1. Codes 3 and 8 are never
//   derived from a result: Phase 0 has no evidence of how Claude reports a
//   terminal permission failure or a provider error, so they stay generic.
// Adapter-side failures: start or handshake failure -> 5, mode not
// preserved -> 6.
ClaudeOutcome classifyClaudeOutcome(const ClaudeOutcomeInput &input);

} // namespace licode
