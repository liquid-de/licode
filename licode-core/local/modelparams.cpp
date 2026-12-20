// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 Licode contributors

#include "local/modelparams.h"
#include <QJsonArray>
#include <QJsonValue>
#include <cmath>

namespace licode {

bool LocalModelParams::isEmpty() const {
    return !think.has_value() &&
           reasoningEffort.isEmpty() &&
           !temperature.has_value() &&
           !topP.has_value() &&
           !topK.has_value() &&
           !minP.has_value() &&
           !repeatPenalty.has_value() &&
           !numCtx.has_value() &&
           !maxTokens.has_value() &&
           !seed.has_value() &&
           stop.isEmpty();
}

bool parseLocalModelParams(const QJsonObject &obj, LocalModelParams *out, QString *error) {
    LocalModelParams p;
    for (auto it = obj.begin(); it != obj.end(); ++it) {
        const QString &key = it.key();
        const QJsonValue &val = it.value();

        if (val.isNull()) {
            continue;
        }

        if (key == QLatin1String("think")) {
            if (val.isBool()) {
                p.think = val.toBool();
            } else {
                if (error) *error = QStringLiteral("think must be bool");
                return false;
            }
        } else if (key == QLatin1String("reasoning_effort")) {
            if (val.isString()) {
                QString s = val.toString();
                if (s == QLatin1String("low") || s == QLatin1String("medium") || s == QLatin1String("high")) {
                    p.reasoningEffort = s;
                } else {
                    if (error) *error = QStringLiteral("reasoning_effort must be one of low/medium/high");
                    return false;
                }
            } else {
                if (error) *error = QStringLiteral("reasoning_effort must be string");
                return false;
            }
        } else if (key == QLatin1String("temperature")) {
            if (val.isDouble()) {
                double d = val.toDouble();
                if (d >= 0.0 && d <= 2.0) {
                    p.temperature = d;
                } else {
                    if (error) *error = QStringLiteral("temperature must be number 0..2");
                    return false;
                }
            } else {
                if (error) *error = QStringLiteral("temperature must be number");
                return false;
            }
        } else if (key == QLatin1String("top_p")) {
            if (val.isDouble()) {
                double d = val.toDouble();
                if (d >= 0.0 && d <= 1.0) {
                    p.topP = d;
                } else {
                    if (error) *error = QStringLiteral("top_p must be number 0..1");
                    return false;
                }
            } else {
                if (error) *error = QStringLiteral("top_p must be number");
                return false;
            }
        } else if (key == QLatin1String("top_k")) {
            if (val.isDouble()) {
                double d = val.toDouble();
                if (d >= 0.0 && d <= 1000.0 && d == std::floor(d)) {
                    p.topK = static_cast<int>(d);
                } else {
                    if (error) *error = QStringLiteral("top_k must be integer 0..1000");
                    return false;
                }
            } else {
                if (error) *error = QStringLiteral("top_k must be integer");
                return false;
            }
        } else if (key == QLatin1String("min_p")) {
            if (val.isDouble()) {
                double d = val.toDouble();
                if (d >= 0.0 && d <= 1.0) {
                    p.minP = d;
                } else {
                    if (error) *error = QStringLiteral("min_p must be number 0..1");
                    return false;
                }
            } else {
                if (error) *error = QStringLiteral("min_p must be number");
                return false;
            }
        } else if (key == QLatin1String("repeat_penalty")) {
            if (val.isDouble()) {
                double d = val.toDouble();
                if (d >= 0.0 && d <= 2.0) {
                    p.repeatPenalty = d;
                } else {
                    if (error) *error = QStringLiteral("repeat_penalty must be number 0..2");
                    return false;
                }
            } else {
                if (error) *error = QStringLiteral("repeat_penalty must be number");
                return false;
            }
        } else if (key == QLatin1String("num_ctx")) {
            if (val.isDouble()) {
                double d = val.toDouble();
                if (d >= 256.0 && d <= 1048576.0 && d == std::floor(d)) {
                    p.numCtx = static_cast<int>(d);
                } else {
                    if (error) *error = QStringLiteral("num_ctx must be integer 256..1048576");
                    return false;
                }
            } else {
                if (error) *error = QStringLiteral("num_ctx must be integer");
                return false;
            }
        } else if (key == QLatin1String("max_tokens")) {
            if (val.isDouble()) {
                double d = val.toDouble();
                if (d >= 1.0 && d <= 1048576.0 && d == std::floor(d)) {
                    p.maxTokens = static_cast<int>(d);
                } else {
                    if (error) *error = QStringLiteral("max_tokens must be integer 1..1048576");
                    return false;
                }
            } else {
                if (error) *error = QStringLiteral("max_tokens must be integer");
                return false;
            }
        } else if (key == QLatin1String("seed")) {
            if (val.isDouble()) {
                double d = val.toDouble();
                if (d >= -2147483648.0 && d <= 2147483647.0 && d == std::floor(d)) {
                    p.seed = static_cast<int>(d);
                } else {
                    if (error) *error = QStringLiteral("seed must be integer -2147483648..2147483647");
                    return false;
                }
            } else {
                if (error) *error = QStringLiteral("seed must be integer");
                return false;
            }
        } else if (key == QLatin1String("stop")) {
            if (val.isArray()) {
                QJsonArray arr = val.toArray();
                if (arr.size() >= 1 && arr.size() <= 8) {
                    p.stop.clear();
                    for (const QJsonValue &v : arr) {
                        if (v.isString()) {
                            QString s = v.toString();
                            if (!s.isEmpty() && s.length() <= 64) {
                                p.stop.append(s);
                            } else {
                                if (error) *error = QStringLiteral("stop elements must be non-empty and <= 64 chars");
                                return false;
                            }
                        } else {
                            if (error) *error = QStringLiteral("stop elements must be strings");
                            return false;
                        }
                    }
                } else {
                    if (error) *error = QStringLiteral("stop must be array of 1..8 strings");
                    return false;
                }
            } else {
                if (error) *error = QStringLiteral("stop must be array");
                return false;
            }
        } else {
            if (error) *error = QStringLiteral("unknown parameter \"") + key + QLatin1Char('"');
            return false;
        }
    }

    if (out) {
        *out = p;
    }
    return true;
}

QJsonObject localModelParamsToJson(const LocalModelParams &params) {
    QJsonObject obj;
    if (params.think.has_value()) {
        obj[QStringLiteral("think")] = QJsonValue(params.think.value());
    }
    if (!params.reasoningEffort.isEmpty()) {
        obj[QStringLiteral("reasoning_effort")] = QJsonValue(params.reasoningEffort);
    }
    if (params.temperature.has_value()) {
        obj[QStringLiteral("temperature")] = QJsonValue(params.temperature.value());
    }
    if (params.topP.has_value()) {
        obj[QStringLiteral("top_p")] = QJsonValue(params.topP.value());
    }
    if (params.topK.has_value()) {
        obj[QStringLiteral("top_k")] = QJsonValue(params.topK.value());
    }
    if (params.minP.has_value()) {
        obj[QStringLiteral("min_p")] = QJsonValue(params.minP.value());
    }
    if (params.repeatPenalty.has_value()) {
        obj[QStringLiteral("repeat_penalty")] = QJsonValue(params.repeatPenalty.value());
    }
    if (params.numCtx.has_value()) {
        obj[QStringLiteral("num_ctx")] = QJsonValue(params.numCtx.value());
    }
    if (params.maxTokens.has_value()) {
        obj[QStringLiteral("max_tokens")] = QJsonValue(params.maxTokens.value());
    }
    if (params.seed.has_value()) {
        obj[QStringLiteral("seed")] = QJsonValue(params.seed.value());
    }
    if (!params.stop.isEmpty()) {
        obj[QStringLiteral("stop")] = QJsonArray::fromStringList(params.stop);
    }
    return obj;
}

LocalModelParams mergeLocalModelParams(const LocalModelParams &defaults, const LocalModelParams &model) {
    LocalModelParams p = defaults;
    if (model.think.has_value()) {
        p.think = model.think;
    }
    if (!model.reasoningEffort.isEmpty()) {
        p.reasoningEffort = model.reasoningEffort;
    }
    if (model.temperature.has_value()) {
        p.temperature = model.temperature;
    }
    if (model.topP.has_value()) {
        p.topP = model.topP;
    }
    if (model.topK.has_value()) {
        p.topK = model.topK;
    }
    if (model.minP.has_value()) {
        p.minP = model.minP;
    }
    if (model.repeatPenalty.has_value()) {
        p.repeatPenalty = model.repeatPenalty;
    }
    if (model.numCtx.has_value()) {
        p.numCtx = model.numCtx;
    }
    if (model.maxTokens.has_value()) {
        p.maxTokens = model.maxTokens;
    }
    if (model.seed.has_value()) {
        p.seed = model.seed;
    }
    if (!model.stop.isEmpty()) {
        p.stop = model.stop;
    }
    return p;
}

QJsonObject localModelParamsRequestFields(const LocalModelParams &params, const QString &backend) {
    if (backend == QLatin1String("open-webui")) {
        QJsonObject obj;
        QJsonObject paramsJson = localModelParamsToJson(params);
        if (!paramsJson.isEmpty()) {
            obj[QStringLiteral("params")] = QJsonValue(paramsJson);
        }
        return obj;
    } else if (backend == QLatin1String("ollama")) {
        QJsonObject obj;
        if (params.temperature.has_value()) {
            obj[QStringLiteral("temperature")] = QJsonValue(params.temperature.value());
        }
        if (params.topP.has_value()) {
            obj[QStringLiteral("top_p")] = QJsonValue(params.topP.value());
        }
        if (params.seed.has_value()) {
            obj[QStringLiteral("seed")] = QJsonValue(params.seed.value());
        }
        if (params.maxTokens.has_value()) {
            obj[QStringLiteral("max_tokens")] = QJsonValue(params.maxTokens.value());
        }
        if (!params.stop.isEmpty()) {
            obj[QStringLiteral("stop")] = QJsonArray::fromStringList(params.stop);
        }

        if (params.think.has_value()) {
            if (params.think.value()) {
                if (!params.reasoningEffort.isEmpty()) {
                    obj[QStringLiteral("reasoning_effort")] = QJsonValue(params.reasoningEffort);
                } else {
                    obj[QStringLiteral("reasoning_effort")] = QJsonValue(QStringLiteral("medium"));
                }
            } else {
                obj[QStringLiteral("reasoning_effort")] = QJsonValue(QStringLiteral("none"));
            }
        } else if (!params.reasoningEffort.isEmpty()) {
            obj[QStringLiteral("reasoning_effort")] = QJsonValue(params.reasoningEffort);
        }
        return obj;
    }
    return QJsonObject();
}

} // namespace licode
