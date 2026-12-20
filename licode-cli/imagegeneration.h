// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 Licode contributors

#pragma once

#include <QByteArray>
#include <QJsonObject>
#include <QObject>
#include <QProcessEnvironment>

#include <memory>

class QTemporaryDir;

namespace licode {
struct UserConfig;
}

namespace licode::cli {

constexpr qsizetype kMaxPublishedImageBytes = 10 * 1024 * 1024;
constexpr qsizetype kMaxPublishedImageBase64 = (kMaxPublishedImageBytes + 2) / 3 * 4;

QByteArray readImageFile(const QString &path);
QByteArray readWorkspaceImage(const QString &directory, const QString &path);
QByteArray codexImageBytes(const QJsonObject &item, const QProcessEnvironment &environment);

class ImageGeneration final : public QObject
{
    Q_OBJECT

public:
    explicit ImageGeneration(QObject *parent);
    ~ImageGeneration() override;
    QString start(const UserConfig &config, const QString &prompt, QString *error);

Q_SIGNALS:
    void finished(const QByteArray &bytes, const QString &error);

private:
    bool startCodex(const QString &prompt, QString *error);
    void startApi(const QString &provider, const QString &key, const QString &prompt);
    void complete(const QByteArray &bytes, const QString &error);

    std::unique_ptr<QTemporaryDir> m_scratch;
    bool m_finished = false;
};

} // namespace licode::cli
