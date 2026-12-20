// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 Licode contributors

#include "local/modelparams.h"
#include "config.h"
#include <QJsonArray>
#include <QJsonObject>
#include <QFile>
#include <QTemporaryDir>
#include <QTest>

using namespace licode;

class TestLocalModelParams : public QObject {
    Q_OBJECT
private slots:
    void parseAllFields() {
        QJsonObject obj;
        obj.insert(QStringLiteral("think"), false);
        obj.insert(QStringLiteral("reasoning_effort"), QStringLiteral("high"));
        obj.insert(QStringLiteral("temperature"), 0.2);
        obj.insert(QStringLiteral("top_p"), 0.9);
        obj.insert(QStringLiteral("top_k"), 40);
        obj.insert(QStringLiteral("min_p"), 0.05);
        obj.insert(QStringLiteral("repeat_penalty"), 1.1);
        obj.insert(QStringLiteral("num_ctx"), 16384);
        obj.insert(QStringLiteral("max_tokens"), 4096);
        obj.insert(QStringLiteral("seed"), 7);
        QJsonArray stop;
        stop.append(QStringLiteral("</s>"));
        obj.insert(QStringLiteral("stop"), stop);

        LocalModelParams params;
        QString error;
        QVERIFY(parseLocalModelParams(obj, &params, &error));
        QVERIFY(error.isEmpty());

        QCOMPARE(params.think.value(), false);
        QCOMPARE(params.reasoningEffort, QStringLiteral("high"));
        QCOMPARE(params.temperature.value(), 0.2);
        QCOMPARE(params.topP.value(), 0.9);
        QCOMPARE(params.topK.value(), 40);
        QCOMPARE(params.minP.value(), 0.05);
        QCOMPARE(params.repeatPenalty.value(), 1.1);
        QCOMPARE(params.numCtx.value(), 16384);
        QCOMPARE(params.maxTokens.value(), 4096);
        QCOMPARE(params.seed.value(), 7);
        QCOMPARE(params.stop, QStringList{QStringLiteral("</s>")});

        QCOMPARE(localModelParamsToJson(params), obj);
    }

    void nullIsUnset() {
        QJsonObject obj;
        obj.insert(QStringLiteral("temperature"), QJsonValue(QJsonValue::Null));
        LocalModelParams params;
        QString error;
        QVERIFY(parseLocalModelParams(obj, &params, &error));
        QVERIFY(params.isEmpty());
    }

    void rejectsBadInput() {
        QList<QJsonObject> badInputs = {
            { {QStringLiteral("foo"), 1} },
            { {QStringLiteral("think"), QStringLiteral("no")} },
            { {QStringLiteral("reasoning_effort"), QStringLiteral("max")} },
            { {QStringLiteral("temperature"), 2.5} },
            { {QStringLiteral("top_k"), 1.5} },
            { {QStringLiteral("num_ctx"), 100} },
            { {QStringLiteral("stop"), QJsonArray{}} },
            { {QStringLiteral("stop"), QJsonArray{QStringLiteral("")}}}
        };

        for (const QJsonObject &obj : badInputs) {
            LocalModelParams params;
            params.seed = 1;
            QString error;
            QVERIFY(!parseLocalModelParams(obj, &params, &error));
            QVERIFY(!error.isEmpty());
            QCOMPARE(params.seed.value(), 1);
        }
    }

    void mergePrefersModel() {
        LocalModelParams defaults;
        defaults.temperature = 0.5;
        defaults.topK = 20;

        LocalModelParams model;
        model.temperature = 0.1;

        LocalModelParams merged = mergeLocalModelParams(defaults, model);
        QCOMPARE(merged.temperature.value(), 0.1);
        QCOMPARE(merged.topK.value(), 20);
    }

    void openWebUiFields() {
        LocalModelParams params;
        params.numCtx = 8192;
        params.think = false;

        QJsonObject result = localModelParamsRequestFields(params, QStringLiteral("open-webui"));
        QJsonObject paramsObj = result.value(QStringLiteral("params")).toObject();
        QCOMPARE(paramsObj.value(QStringLiteral("num_ctx")).toInt(), 8192);
        QCOMPARE(paramsObj.value(QStringLiteral("think")).toBool(), false);

        LocalModelParams empty;
        QCOMPARE(localModelParamsRequestFields(empty, QStringLiteral("open-webui")), QJsonObject());
    }

    void ollamaFields() {
        LocalModelParams params;
        params.temperature = 0.3;
        params.topK = 40;
        params.numCtx = 8192;
        params.think = false;

        QJsonObject result = localModelParamsRequestFields(params, QStringLiteral("ollama"));
        QCOMPARE(result.value(QStringLiteral("temperature")).toDouble(), 0.3);
        QCOMPARE(result.value(QStringLiteral("reasoning_effort")).toString(), QStringLiteral("none"));
        QVERIFY(!result.contains(QStringLiteral("top_k")));
        QVERIFY(!result.contains(QStringLiteral("num_ctx")));

        LocalModelParams thinkTrue;
        thinkTrue.think = true;
        // reasoningEffort is empty
        QJsonObject result2 = localModelParamsRequestFields(thinkTrue, QStringLiteral("ollama"));
        QCOMPARE(result2.value(QStringLiteral("reasoning_effort")).toString(), QStringLiteral("medium"));

        LocalModelParams thinkUnset;
        thinkUnset.think = std::nullopt;
        thinkUnset.reasoningEffort = QStringLiteral("low");
        QJsonObject result3 = localModelParamsRequestFields(thinkUnset, QStringLiteral("ollama"));
        QCOMPARE(result3.value(QStringLiteral("reasoning_effort")).toString(), QStringLiteral("low"));

        LocalModelParams other;
        QJsonObject result4 = localModelParamsRequestFields(other, QStringLiteral("other"));
        QCOMPARE(result4, QJsonObject());
    }

    void configRoundTrip() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        UserConfig cfg;
        cfg.localModelParams[QStringLiteral("*")].temperature = 0.65;
        cfg.localModelParams[QStringLiteral("gemma4:12b")].numCtx = 32768;
        cfg.localModelParams[QStringLiteral("gemma4:12b")].think = false;
        cfg.localModelParams[QStringLiteral("empty")] = LocalModelParams();
        QString err;
        QVERIFY2(saveProviderSettings(cfg, &err, dir.path()), qPrintable(err));
        const UserConfig loaded = loadUserConfig(dir.path());
        QVERIFY(loaded.problems.isEmpty());
        QCOMPARE(loaded.localModelParams.size(), 2);
        QVERIFY(!loaded.localModelParams.contains(QStringLiteral("empty")));
        QVERIFY(loaded.localModelParams.value(QStringLiteral("*")) == cfg.localModelParams.value(QStringLiteral("*")));
        QVERIFY(loaded.localModelParams.value(QStringLiteral("gemma4:12b")) == cfg.localModelParams.value(QStringLiteral("gemma4:12b")));
        const LocalModelParams g = effectiveLocalModelParams(loaded, QStringLiteral("gemma4:12b"));
        QCOMPARE(g.temperature.value(), 0.65);
        QCOMPARE(g.numCtx.value(), 32768);
        QCOMPARE(g.think.value(), false);
        const LocalModelParams o = effectiveLocalModelParams(loaded, QStringLiteral("other"));
        QCOMPARE(o.temperature.value(), 0.65);
        QVERIFY(!o.numCtx.has_value());
    }

    void configBadEntry() {
        QTemporaryDir dir;
        const QString path = dir.path() + QStringLiteral("/providers.json");
        QFile f(path);
        QVERIFY(f.open(QIODevice::WriteOnly));
        f.write(R"({"local":{"modelParams":{"ok":{"top_k":40},"bad":{"temperature":9}}}})");
        f.close();
        QVERIFY(QFile::setPermissions(path, QFileDevice::ReadOwner | QFileDevice::WriteOwner));
        const UserConfig loaded = loadUserConfig(dir.path());
        QCOMPARE(loaded.localModelParams.value(QStringLiteral("ok")).topK.value(), 40);
        QVERIFY(!loaded.localModelParams.contains(QStringLiteral("bad")));
        bool found = false;
        for (const ConfigProblem &p : loaded.problems) found = found || p.message.contains(QStringLiteral("local.modelParams.bad"));
        QVERIFY(found);
    }
};

QTEST_GUILESS_MAIN(TestLocalModelParams)

#include "test_local_model_params.moc"
