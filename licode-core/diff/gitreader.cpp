// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 Licode contributors

#include "gitreader.h"

#include <QCryptographicHash>
#include <QDir>
#include <QFileInfo>
#include <QProcess>
#include <QStandardPaths>

namespace licode {

QString GitReader::findGit(const QProcessEnvironment &environment)
{
    const QStringList dirs = environment.value(QStringLiteral("PATH")).split(QLatin1Char(':'), Qt::SkipEmptyParts);
    for (const QString &dir : dirs) {
        if (!QDir::isAbsolutePath(dir))
            continue;
        const QFileInfo fi(dir + QStringLiteral("/git"));
        if (fi.isFile() && fi.isExecutable())
            return fi.absoluteFilePath();
    }
    return {};
}

GitReader::GitReader(QString git, QString workTree, QProcessEnvironment environment)
    : m_git(std::move(git))
    , m_workTree(std::move(workTree))
    , m_env(std::move(environment))
{
    // No prompts, no pager, no optional locks, C messages.
    m_env.insert(QStringLiteral("GIT_TERMINAL_PROMPT"), QStringLiteral("0"));
    m_env.insert(QStringLiteral("GIT_OPTIONAL_LOCKS"), QStringLiteral("0"));
    m_env.insert(QStringLiteral("GIT_PAGER"), QStringLiteral("cat"));
    m_env.insert(QStringLiteral("LC_ALL"), QStringLiteral("C"));
    for (const char *v : {"GIT_DIR", "GIT_WORK_TREE", "GIT_INDEX_FILE", "GIT_OBJECT_DIRECTORY",
                          "GIT_ALTERNATE_OBJECT_DIRECTORIES", "GIT_CONFIG_PARAMETERS", "GIT_CONFIG_COUNT",
                          "GIT_EXTERNAL_DIFF", "GIT_EXEC_PATH"})
        m_env.remove(QString::fromLatin1(v));
    if (m_git.isEmpty()) {
        m_error = QStringLiteral("git was not found on PATH");
        return;
    }
    const Output top = run({QStringLiteral("rev-parse"), QStringLiteral("--show-toplevel"),
                            QStringLiteral("--show-object-format")});
    if (!top.ok) {
        m_error = top.error;
        return;
    }
    const QList<QByteArray> lines = top.out.split('\n');
    if (lines.size() >= 2 && lines.at(1).trimmed() == "sha256")
        m_objectFormat = QStringLiteral("sha256");
    m_valid = true;
}

GitReader::Output GitReader::run(const QStringList &args, const QByteArray &input, int timeoutMs)
{
    Output o;
    QProcess p;
    p.setProgram(m_git);
    p.setArguments(QStringList{QStringLiteral("--no-optional-locks"),
                               QStringLiteral("-c"), QStringLiteral("core.fsmonitor=false"),
                               QStringLiteral("-c"), QStringLiteral("core.untrackedCache=false"),
                               QStringLiteral("-c"), QStringLiteral("core.hooksPath=/dev/null"),
                               QStringLiteral("-c"), QStringLiteral("core.quotePath=false"),
                               QStringLiteral("-C"), m_workTree}
                   + args);
    p.setProcessEnvironment(m_env);
    p.setWorkingDirectory(m_workTree);
    p.start();
    if (!p.waitForStarted(10000)) {
        o.error = QStringLiteral("git could not be started");
        return o;
    }
    if (!input.isEmpty())
        p.write(input);
    p.closeWriteChannel();
    // Read as it comes so a large output never fills the pipe.
    while (p.state() != QProcess::NotRunning) {
        if (!p.waitForReadyRead(timeoutMs) && p.state() != QProcess::NotRunning) {
            p.kill();
            p.waitForFinished();
            o.error = QStringLiteral("git did not answer in time");
            return o;
        }
        o.out += p.readAllStandardOutput();
    }
    o.out += p.readAllStandardOutput();
    if (p.exitStatus() != QProcess::NormalExit || p.exitCode() != 0) {
        o.error = QString::fromUtf8(p.readAllStandardError()).trimmed().left(300);
        if (o.error.isEmpty())
            o.error = QStringLiteral("git exited with status %1").arg(p.exitCode());
        return o;
    }
    o.ok = true;
    return o;
}

std::optional<QMap<QString, GitReader::Entry>> GitReader::parseEntries(const QByteArray &out, bool tree)
{
    QMap<QString, Entry> map;
    for (const QByteArray &rec : out.split('\0')) {
        if (rec.isEmpty())
            continue;
        const qsizetype tab = rec.indexOf('\t');
        if (tab < 0)
            return std::nullopt;
        const QList<QByteArray> meta = rec.left(tab).split(' ');
        const QString path = QString::fromUtf8(rec.mid(tab + 1));
        if (meta.size() < 3)
            return std::nullopt;
        // ls-files -s: "<mode> <oid> <stage>"; ls-tree: "<mode> <type> <oid>"
        Entry e{QString::fromLatin1(meta.at(0)), tree ? meta.at(2) : meta.at(1)};
        if (!tree && meta.at(2) != "0") {
            // A conflicted path: keep one entry, marked by an empty ID.
            e.oid.clear();
        }
        map.insert(path, e);
    }
    return map;
}

std::optional<QMap<QString, GitReader::Entry>> GitReader::index()
{
    if (!m_valid)
        return std::nullopt;
    const Output o = run({QStringLiteral("ls-files"), QStringLiteral("-s"), QStringLiteral("-z")});
    if (!o.ok) {
        m_error = o.error;
        return std::nullopt;
    }
    return parseEntries(o.out, false);
}

std::optional<QMap<QString, GitReader::Entry>> GitReader::headTree()
{
    if (!m_valid)
        return std::nullopt;
    const Output head = run({QStringLiteral("rev-parse"), QStringLiteral("-q"), QStringLiteral("--verify"),
                             QStringLiteral("HEAD^{commit}")});
    if (!head.ok)
        return QMap<QString, Entry>{}; // unborn branch: nothing committed yet
    const Output o = run({QStringLiteral("ls-tree"), QStringLiteral("-r"), QStringLiteral("-z"),
                          QStringLiteral("--full-tree"), QStringLiteral("HEAD")});
    if (!o.ok) {
        m_error = o.error;
        return std::nullopt;
    }
    return parseEntries(o.out, true);
}

std::optional<QStringList> GitReader::untracked()
{
    if (!m_valid)
        return std::nullopt;
    const Output o = run({QStringLiteral("ls-files"), QStringLiteral("-z"), QStringLiteral("--others"),
                          QStringLiteral("--exclude-standard"), QStringLiteral("--full-name")});
    if (!o.ok) {
        m_error = o.error;
        return std::nullopt;
    }
    QStringList out;
    for (const QByteArray &rec : o.out.split('\0')) {
        if (!rec.isEmpty())
            out << QString::fromUtf8(rec);
    }
    return out;
}

QHash<QByteArray, qint64> GitReader::blobSizes(const QList<QByteArray> &oids)
{
    QHash<QByteArray, qint64> out;
    if (!m_valid || oids.isEmpty())
        return out;
    QByteArray input;
    for (const QByteArray &id : oids)
        input += id + '\n';
    const Output o = run({QStringLiteral("cat-file"), QStringLiteral("--batch-check")}, input);
    if (!o.ok)
        return out;
    for (const QByteArray &line : o.out.split('\n')) {
        const QList<QByteArray> parts = line.split(' ');
        if (parts.size() == 3 && parts.at(1) == "blob")
            out.insert(parts.at(0), parts.at(2).toLongLong());
    }
    return out;
}

QHash<QByteArray, QByteArray> GitReader::readBlobs(const QList<QByteArray> &oids, qint64 maxBytes)
{
    QHash<QByteArray, QByteArray> out;
    if (!m_valid || oids.isEmpty())
        return out;
    // Sizes first, so oversized blobs are never read.
    const QHash<QByteArray, qint64> sizes = blobSizes(oids);
    QByteArray input;
    QList<QByteArray> wanted;
    for (const QByteArray &id : oids) {
        if (sizes.contains(id) && sizes.value(id) <= maxBytes && !wanted.contains(id)) {
            input += id + '\n';
            wanted << id;
        }
    }
    if (wanted.isEmpty())
        return out;
    // cat-file --batch without --filters or --textconv: raw object contents.
    const Output o = run({QStringLiteral("cat-file"), QStringLiteral("--batch")}, input);
    if (!o.ok)
        return out;
    qsizetype pos = 0;
    while (pos < o.out.size()) {
        const qsizetype nl = o.out.indexOf('\n', pos);
        if (nl < 0)
            break;
        const QList<QByteArray> header = o.out.mid(pos, nl - pos).split(' ');
        pos = nl + 1;
        if (header.size() != 3)
            continue; // "<oid> missing"
        const qint64 size = header.at(2).toLongLong();
        if (header.at(1) == "blob")
            out.insert(header.at(0), o.out.mid(pos, size));
        pos += size + 1; // contents, then a newline
    }
    return out;
}

QByteArray GitReader::blobId(const QByteArray &content) const
{
    return blobId(content, m_objectFormat);
}

QByteArray GitReader::blobId(const QByteArray &content, const QString &objectFormat)
{
    QCryptographicHash h(objectFormat == QLatin1String("sha256") ? QCryptographicHash::Sha256 : QCryptographicHash::Sha1);
    h.addData(QByteArray(QByteArray("blob ") + QByteArray::number(content.size()) + '\0'));
    h.addData(content);
    return h.result().toHex();
}

} // namespace licode
