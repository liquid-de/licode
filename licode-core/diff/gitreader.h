// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 Licode contributors

#pragma once

#include <QByteArray>
#include <QHash>
#include <QMap>
#include <QProcessEnvironment>
#include <QString>
#include <QStringList>

#include <optional>

namespace licode {

// Read-only access to a Git work tree for diffs.
//
// Licode runs git only with commands that read: ls-files, ls-tree,
// cat-file and rev-parse, with --no-optional-locks, so the index is never
// refreshed or locked. It never asks git to hash or compare working files:
// that could run the project's clean filters, textconv or external diff
// drivers (.gitattributes plus .git/config), which are project-controlled
// commands. Licode hashes working files itself instead. The fsmonitor and
// untracked-cache features, which can also run a configured command, are
// turned off on the command line, and hooks point at /dev/null.
class GitReader
{
public:
    struct Entry {
        QString mode;  // "100644", "100755", "120000" (symlink), "160000" (submodule)
        QByteArray oid; // hex object ID
    };

    // `git` from the runtime environment's PATH. Empty when not found.
    static QString findGit(const QProcessEnvironment &environment);

    GitReader(QString git, QString workTree, QProcessEnvironment environment);

    bool isValid() const { return m_valid; }
    QString error() const { return m_error; }
    QString workTree() const { return m_workTree; }
    // "sha1" or "sha256".
    QString objectFormat() const { return m_objectFormat; }

    // Paths are relative to the work tree, with '/' separators.
    std::optional<QMap<QString, Entry>> index();
    std::optional<QMap<QString, Entry>> headTree(); // empty map for an unborn branch
    // Untracked files that are not ignored (.gitignore, info/exclude, the
    // user's excludes file).
    std::optional<QStringList> untracked();
    // Object contents by ID; IDs missing from the result could not be read.
    // Blobs larger than `maxBytes` are skipped.
    QHash<QByteArray, QByteArray> readBlobs(const QList<QByteArray> &oids, qint64 maxBytes);
    // Object sizes, without reading contents.
    QHash<QByteArray, qint64> blobSizes(const QList<QByteArray> &oids);

    // The ID git would give `content` as a blob in this repository.
    QByteArray blobId(const QByteArray &content) const;
    static QByteArray blobId(const QByteArray &content, const QString &objectFormat);

private:
    struct Output {
        bool ok = false;
        QByteArray out;
        QString error;
    };
    Output run(const QStringList &args, const QByteArray &input = {}, int timeoutMs = 60000);
    std::optional<QMap<QString, Entry>> parseEntries(const QByteArray &out, bool tree);

    QString m_git;
    QString m_workTree;
    QProcessEnvironment m_env;
    QString m_objectFormat = QStringLiteral("sha1");
    bool m_valid = false;
    QString m_error;
};

} // namespace licode
