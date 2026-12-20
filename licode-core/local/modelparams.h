// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 Licode contributors

#pragma once

#include <QJsonObject>
#include <QString>
#include <QStringList>

#include <optional>

namespace licode {

// Advanced sampling/runtime parameters for local models, like Open WebUI's
// "Advanced Params". An unset field means "provider default": it is not sent.
// JSON keys (snake_case, as in Open WebUI) and accepted ranges:
//   think            bool
//   reasoning_effort "low" | "medium" | "high"
//   temperature      number 0..2
//   top_p            number 0..1
//   top_k            integer 0..1000
//   min_p            number 0..1
//   repeat_penalty   number 0..2
//   num_ctx          integer 256..1048576
//   max_tokens       integer 1..1048576
//   seed             integer -2147483648..2147483647
//   stop             array of 1..8 non-empty strings, each at most 64 chars
struct LocalModelParams {
    std::optional<bool> think;
    QString reasoningEffort; // empty = unset
    std::optional<double> temperature;
    std::optional<double> topP;
    std::optional<int> topK;
    std::optional<double> minP;
    std::optional<double> repeatPenalty;
    std::optional<int> numCtx;
    std::optional<int> maxTokens;
    std::optional<int> seed;
    QStringList stop; // empty = unset

    bool isEmpty() const;
    bool operator==(const LocalModelParams &) const = default;
};

// Parses an object with the keys above. A key with JSON null is treated as
// unset. Unknown keys, wrong types, non-integral numbers for integer fields
// and out-of-range values fail: returns false, sets *error (if non-null) to a
// message naming the key, and leaves *out unchanged.
bool parseLocalModelParams(const QJsonObject &obj, LocalModelParams *out, QString *error);

// The set fields only, with the keys above. Round-trips with parseLocalModelParams.
QJsonObject localModelParamsToJson(const LocalModelParams &params);

// Field by field: a field set in `model` wins, otherwise the one in `defaults`.
LocalModelParams mergeLocalModelParams(const LocalModelParams &defaults, const LocalModelParams &model);

// Extra top-level fields for a /chat/completions request body.
// backend "open-webui": {"params": localModelParamsToJson(params)}, or {} when empty.
// backend "ollama" (OpenAI-compatible /v1, which ignores Ollama options):
//   temperature, top_p, seed, max_tokens, stop (array) when set;
//   reasoning_effort: "none" when think == false; reasoningEffort (or "medium"
//   if empty) when think == true; reasoningEffort when think is unset and it is set.
//   top_k, min_p, repeat_penalty, num_ctx are dropped.
// Any other backend: {}.
QJsonObject localModelParamsRequestFields(const LocalModelParams &params, const QString &backend);

} // namespace licode
