// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 Licode contributors

#include "privatefiles.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonParseError>
#include <QSaveFile>

#include <sys/stat.h>
#include <unistd.h>

namespace licode::PrivateFiles {

QString privacyProblem(const QString &path, bool isDirectory)
{
    struct stat st{};
    const QByteArray native = QFile::encodeName(path);
    if (::lstat(native.constData(), &st) != 0)
        return QStringLiteral("cannot be read");
    if (S_ISLNK(st.st_mode))
        return QStringLiteral("is a symbolic link");
    if (isDirectory ? !S_ISDIR(st.st_mode) : !S_ISREG(st.st_mode))
        return isDirectory ? QStringLiteral("is not a directory") : QStringLiteral("is not a regular file");
    if (st.st_uid != ::geteuid())
        return QStringLiteral("is owned by another user");
    if (st.st_mode & (S_IWGRP | S_IWOTH))
        return QStringLiteral("is writable by group or others (mode %1)")
            .arg(st.st_mode & 07777, 4, 8, QLatin1Char('0'));
    return {};
}

bool ensureDirectory(const QString &path, QString *error)
{
    QFileInfo info(path);
    if (!info.exists()) {
        const QString parent = info.absolutePath();
        if (!QFileInfo::exists(parent) && !QDir().mkpath(parent)) {
            if (error)
                *error = QStringLiteral("%1: cannot create parent directory").arg(parent);
            return false;
        }
        const QByteArray native = QFile::encodeName(path);
        if (::mkdir(native.constData(), 0700) != 0 && !QFileInfo(path).isDir()) {
            if (error)
                *error = QStringLiteral("%1: cannot create directory").arg(path);
            return false;
        }
        ::chmod(native.constData(), 0700);
    }
    const QString problem = privacyProblem(path, true);
    if (!problem.isEmpty()) {
        if (error)
            *error = QStringLiteral("%1 %2").arg(path, problem);
        return false;
    }
    return true;
}

bool writeJson(const QString &path, const QJsonObject &object, QString *error)
{
    if (!ensureDirectory(QFileInfo(path).absolutePath(), error))
        return false;
    QSaveFile file(path);
    if (!file.open(QIODevice::WriteOnly)) {
        if (error)
            *error = QStringLiteral("%1: %2").arg(path, file.errorString());
        return false;
    }
    // QSaveFile writes a temporary file in the same directory: restrict it
    // before any content is written.
    file.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner);
    file.write(QJsonDocument(object).toJson(QJsonDocument::Indented));
    if (!file.commit()) {
        if (error)
            *error = QStringLiteral("%1: %2").arg(path, file.errorString());
        return false;
    }
    ::chmod(QFile::encodeName(path).constData(), 0600);
    return true;
}

ReadResult readJson(const QString &path, qint64 maxBytes)
{
    ReadResult r;
    if (!QFileInfo::exists(path) && !QFileInfo(path).isSymLink())
        return r;
    r.exists = true;
    const QString dirProblem = privacyProblem(QFileInfo(path).absolutePath(), true);
    if (!dirProblem.isEmpty()) {
        r.problem = QStringLiteral("its directory %1").arg(dirProblem);
        return r;
    }
    const QString problem = privacyProblem(path, false);
    if (!problem.isEmpty()) {
        r.problem = problem;
        return r;
    }
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly)) {
        r.problem = file.errorString();
        return r;
    }
    QJsonParseError err{};
    const QJsonDocument doc = QJsonDocument::fromJson(file.read(maxBytes), &err);
    if (err.error != QJsonParseError::NoError || !doc.isObject()) {
        r.problem = err.error != QJsonParseError::NoError
            ? QStringLiteral("is not valid JSON (%1)").arg(err.errorString())
            : QStringLiteral("is not a JSON object");
        return r;
    }
    r.ok = true;
    r.object = doc.object();
    return r;
}

} // namespace licode::PrivateFiles
