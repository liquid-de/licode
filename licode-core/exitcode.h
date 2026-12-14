// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 Licode contributors

#pragma once

namespace licode {

// Headless exit codes, as documented in docs/PLAN.md ("Headless CLI behavior").
enum ExitCode : int {
    ExitSuccess = 0,             // structured success, incl. recovered denials and delivered plans
    ExitFailure = 1,             // unclassified failure or missing terminal result
    ExitInvalidArguments = 2,
    ExitPermissionFailure = 3,   // explicit terminal permission failure or missing Bypass opt-in
    ExitAuthFailed = 4,
    ExitBackendUnavailable = 5,  // backend missing, unusable or incompatible
    ExitModeUnsupported = 6,     // backend cannot support the requested permission mode
    ExitTrustUnmet = 7,
    ExitProviderError = 8,
    ExitInterrupted = 130,
};

} // namespace licode
