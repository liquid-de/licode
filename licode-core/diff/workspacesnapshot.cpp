// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 Licode contributors

#include "workspacesnapshot.h"

#include "diff/gitreader.h"
#include "redactor.h"

#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QRegularExpression>
#include <QSet>

#include <sys/stat.h>
#include <unistd.h>

namespace licode {

namespace {

QString sizeText(qint64 bytes)
{
    if (bytes < 1024)
        return QStringLiteral("%1 B").arg(bytes);
    if (bytes < 1024 * 1024)
        return QStringLiteral("%1 KiB").arg(double(bytes) / 1024.0, 0, 'f', 1);
    return QStringLiteral("%1 MiB").arg(double(bytes) / (1024.0 * 1024.0), 0, 'f', 1);
}

bool inExcludedDirectory(const QString &path)
{
    const QStringList parts = path.split(QLatin1Char('/'));
    for (qsizetype i = 0; i + 1 < parts.size(); ++i) {
        if (WorkspaceSnapshot::excludedDirectoryNames().contains(parts.at(i)))
            return true;
    }
    return false;
}

struct IgnoreRule {
    QRegularExpression re;
    bool dirOnly = false;
    bool path = false; // match against the whole relative path
};

QList<IgnoreRule> readIgnoreFile(const QString &file, QStringList *notes)
{
    QList<IgnoreRule> rules;
    QFile f(file);
    if (!f.open(QIODevice::ReadOnly))
        return rules;
    bool negations = false;
    for (QString line : QString::fromUtf8(f.read(256 * 1024)).split(QLatin1Char('\n'))) {
        line = line.trimmed();
        if (line.isEmpty() || line.startsWith(QLatin1Char('#')))
            continue;
        if (line.startsWith(QLatin1Char('!'))) {
            negations = true;
            continue;
        }
        IgnoreRule r;
        if (line.endsWith(QLatin1Char('/'))) {
            r.dirOnly = true;
            line.chop(1);
        }
        if (line.startsWith(QLatin1Char('/')))
            line.remove(0, 1), r.path = true;
        if (line.contains(QLatin1Char('/')))
            r.path = true;
        line.replace(QStringLiteral("**/"), QString());
        r.re = QRegularExpression::fromWildcard(line, Qt::CaseSensitive);
        if (r.re.isValid())
            rules << r;
    }
    if (negations && notes)
        *notes << QStringLiteral("negated .gitignore patterns (!) are not applied outside Git");
    return rules;
}

bool ignored(const QList<IgnoreRule> &rules, const QString &relPath, bool isDir)
{
    const QString base = relPath.section(QLatin1Char('/'), -1);
    for (const IgnoreRule &r : rules) {
        if (r.dirOnly && !isDir)
            continue;
        if (r.re.match(r.path ? relPath : base).hasMatch())
            return true;
    }
    return false;
}

QByteArray hashFile(QFile &f, qint64 size, const QString &format)
{
    QCryptographicHash h(format == QLatin1String("sha256") ? QCryptographicHash::Sha256 : QCryptographicHash::Sha1);
    h.addData(QByteArray(QByteArray("blob ") + QByteArray::number(size) + '\0'));
    while (!f.atEnd()) {
        const QByteArray chunk = f.read(1024 * 1024);
        if (chunk.isEmpty())
            break;
        h.addData(chunk);
    }
    return h.result().toHex();
}

} // namespace

int DiffView::added() const
{
    int n = 0;
    for (const FileChange &f : files)
        n += f.hasTextDiff ? f.diff.added : 0;
    return n;
}

int DiffView::removed() const
{
    int n = 0;
    for (const FileChange &f : files)
        n += f.hasTextDiff ? f.diff.removed : 0;
    return n;
}

bool DiffView::countsComplete() const
{
    for (const FileChange &f : files) {
        if (!f.hasTextDiff)
            return false;
    }
    return !incomplete;
}

const QStringList &WorkspaceSnapshot::excludedDirectoryNames()
{
    static const QStringList names{
        QStringLiteral(".git"), QStringLiteral(".hg"), QStringLiteral(".svn"),
        QStringLiteral("build"), QStringLiteral("node_modules"), QStringLiteral("__pycache__"),
        QStringLiteral(".venv"), QStringLiteral("venv"), QStringLiteral(".tox"),
        QStringLiteral(".mypy_cache"), QStringLiteral(".pytest_cache"), QStringLiteral(".gradle"),
        QStringLiteral("target"), QStringLiteral("dist"), QStringLiteral(".cache"),
        QStringLiteral(".next"), QStringLiteral(".nuxt"),
    };
    return names;
}

WorkspaceSnapshot::WorkspaceSnapshot() = default;
WorkspaceSnapshot::~WorkspaceSnapshot() = default;
WorkspaceSnapshot::WorkspaceSnapshot(WorkspaceSnapshot &&) noexcept = default;
WorkspaceSnapshot &WorkspaceSnapshot::operator=(WorkspaceSnapshot &&) noexcept = default;

WorkspaceSnapshot WorkspaceSnapshot::capture(const QString &root, bool git, const QProcessEnvironment &environment,
                                             const DiffLimits &limits)
{
    WorkspaceSnapshot s;
    s.m_root = root;
    s.m_env = environment;
    s.m_limits = limits;
    if (git) {
        s.m_reader = std::make_unique<GitReader>(GitReader::findGit(environment), root, environment);
        s.m_git = s.m_reader->isValid();
        if (!s.m_git) {
            s.m_gitError = s.m_reader->error();
            s.m_reader.reset();
        }
    }
    if (!s.m_git)
        s.m_ignorePatterns << root + QStringLiteral("/.gitignore");

    QString note;
    const QStringList paths = s.candidatePaths(&note);
    if (!note.isEmpty())
        s.m_notes << note;
    QMap<QString, GitReader::Entry> index;
    if (s.m_git) {
        if (const auto idx = s.m_reader->index())
            index = *idx;
    }
    qint64 budget = limits.maxTotalBytes;
    for (const QString &p : paths) {
        const FileState st = s.readState(p, &budget, true, index.value(p).oid);
        s.m_files.insert(p, st);
    }
    s.m_keptBytes = limits.maxTotalBytes - budget;
    int omittedForBudget = 0;
    for (const FileState &st : std::as_const(s.m_files))
        omittedForBudget += st.omitted.startsWith(QLatin1String("snapshot budget")) ? 1 : 0;
    if (omittedForBudget > 0)
        s.m_notes << QStringLiteral("the snapshot budget (%1) was used up: %2 file%3 kept as metadata only")
                         .arg(sizeText(limits.maxTotalBytes))
                         .arg(omittedForBudget)
                         .arg(omittedForBudget == 1 ? QString() : QStringLiteral("s"));
    return s;
}

QString WorkspaceSnapshot::workingTreeUnavailableReason() const
{
    if (m_git)
        return {};
    if (!m_gitError.isEmpty())
        return QStringLiteral("Git could not read this folder: %1").arg(m_gitError);
    return QStringLiteral("this folder is not in a Git work tree");
}

QStringList WorkspaceSnapshot::candidatePaths(QString *note)
{
    QStringList out;
    if (m_git) {
        QSet<QString> seen;
        if (const auto idx = m_reader->index()) {
            for (auto it = idx->cbegin(); it != idx->cend(); ++it) {
                if (it->mode == QLatin1String("160000"))
                    continue; // submodules: their own work trees
                out << it.key();
                seen.insert(it.key());
            }
        }
        if (const auto untracked = m_reader->untracked()) {
            for (const QString &p : *untracked) {
                if (!seen.contains(p) && !inExcludedDirectory(p))
                    out << p;
            }
        }
        return out;
    }

    // Outside Git: walk the folder, without following symlinked folders.
    QList<IgnoreRule> rules;
    for (const QString &f : std::as_const(m_ignorePatterns))
        rules += readIgnoreFile(f, nullptr);
    QStringList stack{QString()};
    bool limited = false;
    while (!stack.isEmpty() && !limited) {
        const QString rel = stack.takeLast();
        const QDir dir(rel.isEmpty() ? m_root : m_root + QLatin1Char('/') + rel);
        const QFileInfoList entries = dir.entryInfoList(QDir::AllEntries | QDir::Hidden | QDir::System | QDir::NoDotAndDotDot,
                                                        QDir::Name);
        for (const QFileInfo &fi : entries) {
            const QString path = rel.isEmpty() ? fi.fileName() : rel + QLatin1Char('/') + fi.fileName();
            if (fi.isDir() && !fi.isSymLink()) {
                if (!excludedDirectoryNames().contains(fi.fileName()) && !ignored(rules, path, true))
                    stack << path;
                continue;
            }
            if (ignored(rules, path, false))
                continue;
            if (out.size() >= m_limits.maxFiles) {
                limited = true;
                break;
            }
            out << path;
        }
    }
    if (limited && note)
        *note = QStringLiteral("only the first %1 files are compared").arg(m_limits.maxFiles);
    out.sort();
    return out;
}

WorkspaceSnapshot::FileState WorkspaceSnapshot::readState(const QString &path, qint64 *budget, bool keep,
                                                           const QByteArray &indexOid)
{
    FileState st;
    const QString full = m_root + QLatin1Char('/') + path;
    struct stat sb{};
    if (::lstat(QFile::encodeName(full).constData(), &sb) != 0)
        return st; // absent
    const QString format = m_reader ? m_reader->objectFormat() : QStringLiteral("sha1");
    if (S_ISLNK(sb.st_mode)) {
        QByteArray target(4096, '\0');
        const ssize_t n = ::readlink(QFile::encodeName(full).constData(), target.data(), size_t(target.size()));
        target.resize(n > 0 ? n : 0);
        st.exists = true;
        st.symlink = true;
        st.size = target.size();
        st.hash = GitReader::blobId(target, format);
        st.kept = true;
        st.content = target;
        return st;
    }
    if (!S_ISREG(sb.st_mode))
        return st; // a folder or device where a file was: treated as absent
    st.exists = true;
    st.size = sb.st_size;
    QFile f(full);
    if (!f.open(QIODevice::ReadOnly)) {
        st.omitted = QStringLiteral("unreadable");
        st.hash = QByteArray("unreadable:") + QByteArray::number(st.size);
        return st;
    }
    if (st.size > m_limits.maxFileBytes) {
        st.hash = hashFile(f, st.size, format);
        st.omitted = QStringLiteral("larger than the per-file limit (%1 > %2)")
                         .arg(sizeText(st.size), sizeText(m_limits.maxFileBytes));
        return st;
    }
    const QByteArray content = f.readAll();
    st.size = content.size();
    st.hash = GitReader::blobId(content, format);
    st.binary = !looksLikeText(content);
    if (!indexOid.isEmpty() && st.hash == indexOid) {
        st.gitOid = indexOid; // the same contents are in Git's object store
        return st;
    }
    if (!keep)
        return st;
    if (st.binary) {
        st.omitted = QStringLiteral("binary file");
        return st;
    }
    if (budget && *budget < content.size()) {
        st.omitted = QStringLiteral("snapshot budget used up (%1)").arg(sizeText(m_limits.maxTotalBytes));
        return st;
    }
    if (budget)
        *budget -= content.size();
    st.kept = true;
    st.content = content;
    return st;
}

std::optional<QByteArray> WorkspaceSnapshot::contentOf(const FileState &state)
{
    if (!state.exists)
        return QByteArray();
    if (state.kept)
        return state.content;
    if (!state.gitOid.isEmpty() && m_reader) {
        const QHash<QByteArray, QByteArray> blobs = m_reader->readBlobs({state.gitOid}, m_limits.maxFileBytes);
        if (blobs.contains(state.gitOid))
            return blobs.value(state.gitOid);
    }
    return std::nullopt;
}

FileChange WorkspaceSnapshot::compare(const QString &path, const QString &section, const FileState &before,
                                      const FileState &after, qint64 *budget)
{
    Q_UNUSED(budget);
    FileChange c;
    c.path = path;
    c.section = section;
    c.oldSize = before.exists ? before.size : -1;
    c.newSize = after.exists ? after.size : -1;
    if (!before.exists)
        c.status = QStringLiteral("added");
    else if (!after.exists)
        c.status = QStringLiteral("deleted");
    else if (before.symlink != after.symlink)
        c.status = QStringLiteral("type changed");
    else
        c.status = QStringLiteral("modified");

    const std::optional<QByteArray> oldContent = contentOf(before);
    const std::optional<QByteArray> newContent = contentOf(after);
    auto why = [](const FileState &s, const char *side) {
        const QString reason = s.omitted.isEmpty() ? QStringLiteral("contents not available") : s.omitted;
        return QStringLiteral("%1: %2").arg(QLatin1StringView(side), reason);
    };
    if (before.binary || after.binary || (oldContent && !looksLikeText(*oldContent))
        || (newContent && !looksLikeText(*newContent))) {
        c.binary = true;
        c.note = QStringLiteral("binary file");
        return c;
    }
    if (!oldContent || !newContent) {
        QStringList reasons;
        if (!oldContent)
            reasons << why(before, "before");
        if (!newContent)
            reasons << why(after, "now");
        c.note = reasons.join(QStringLiteral("; "));
        return c;
    }
    // Redacted before comparison, so a secret never reaches a diff view;
    // a multi-line secret (a private key block) collapses to one line.
    c.diff = diffTexts(Redactor::redact(QString::fromUtf8(*oldContent)), Redactor::redact(QString::fromUtf8(*newContent)));
    if (!c.diff.complete) {
        c.note = QStringLiteral("too many changes to compare line by line");
        return c;
    }
    c.hasTextDiff = true;
    return c;
}

DiffView WorkspaceSnapshot::sessionView()
{
    DiffView view;
    view.name = QStringLiteral("Session");
    view.notes = m_notes;
    QString note;
    QStringList paths = candidatePaths(&note);
    if (!note.isEmpty()) {
        view.notes << note;
        view.incomplete = true;
    }
    QSet<QString> all(paths.cbegin(), paths.cend());
    for (auto it = m_files.cbegin(); it != m_files.cend(); ++it)
        all.insert(it.key());
    QStringList sorted(all.cbegin(), all.cend());
    sorted.sort();

    qint64 budget = m_limits.maxTotalBytes;
    for (const QString &p : sorted) {
        const FileState before = m_files.value(p);
        FileState now = readState(p, nullptr, false, {});
        if (before.exists == now.exists && (!now.exists || (before.hash == now.hash && before.symlink == now.symlink)))
            continue; // unchanged since the session started
        if (now.exists && !now.symlink)
            now = readState(p, &budget, true, {});
        FileChange c = compare(p, QStringLiteral("session"), before, now, &budget);
        if (!c.hasTextDiff)
            view.incomplete = true;
        view.files << c;
    }
    return view;
}

DiffView WorkspaceSnapshot::workingTreeView()
{
    DiffView view;
    view.name = QStringLiteral("Working tree");
    if (!m_git) {
        view.available = false;
        view.unavailableReason = workingTreeUnavailableReason();
        return view;
    }
    const auto head = m_reader->headTree();
    const auto index = m_reader->index();
    const auto untracked = m_reader->untracked();
    if (!head || !index || !untracked) {
        view.available = false;
        view.unavailableReason = QStringLiteral("Git could not list the changes: %1").arg(m_reader->error());
        return view;
    }
    auto blobState = [](const GitReader::Entry *e, qint64 size) {
        FileState s;
        if (!e)
            return s;
        s.exists = true;
        s.symlink = e->mode == QLatin1String("120000");
        s.gitOid = e->oid;
        s.hash = e->oid;
        s.size = size;
        s.omitted = QStringLiteral("larger than the per-file limit or unreadable");
        return s;
    };

    // Sizes of every blob the staged comparison needs, in one call.
    QList<QByteArray> oids;
    QSet<QString> stagedPaths;
    for (auto it = index->cbegin(); it != index->cend(); ++it) {
        const auto h = head->constFind(it.key());
        if (h == head->cend() || h->oid != it->oid || h->mode != it->mode)
            stagedPaths.insert(it.key());
    }
    for (auto it = head->cbegin(); it != head->cend(); ++it) {
        if (!index->contains(it.key()))
            stagedPaths.insert(it.key());
    }
    for (const QString &p : stagedPaths) {
        if (head->contains(p))
            oids << head->value(p).oid;
        if (index->contains(p) && !index->value(p).oid.isEmpty())
            oids << index->value(p).oid;
    }
    const QHash<QByteArray, qint64> sizes = m_reader->blobSizes(oids);

    QStringList stagedSorted(stagedPaths.cbegin(), stagedPaths.cend());
    stagedSorted.sort();
    qint64 budget = m_limits.maxTotalBytes;
    for (const QString &p : stagedSorted) {
        const auto h = head->constFind(p);
        const auto i = index->constFind(p);
        if ((h != head->cend() && h->mode == QLatin1String("160000")) || (i != index->cend() && i->mode == QLatin1String("160000")))
            continue;
        if (i != index->cend() && i->oid.isEmpty()) {
            FileChange c;
            c.path = p;
            c.section = QStringLiteral("staged");
            c.status = QStringLiteral("conflicted");
            c.note = QStringLiteral("unmerged path");
            view.files << c;
            view.incomplete = true;
            continue;
        }
        const FileState before = blobState(h != head->cend() ? &*h : nullptr, h != head->cend() ? sizes.value(h->oid, -1) : -1);
        const FileState after = blobState(i != index->cend() ? &*i : nullptr, i != index->cend() ? sizes.value(i->oid, -1) : -1);
        FileChange c = compare(p, QStringLiteral("staged"), before, after, &budget);
        view.incomplete |= !c.hasTextDiff;
        view.files << c;
    }

    for (auto it = index->cbegin(); it != index->cend(); ++it) {
        if (it->mode == QLatin1String("160000") || it->oid.isEmpty())
            continue;
        const FileState now = readState(it.key(), &budget, true, it->oid);
        if (now.exists && now.hash == it->oid && now.symlink == (it->mode == QLatin1String("120000")))
            continue;
        const FileState before = blobState(&*it, -1);
        FileChange c = compare(it.key(), QStringLiteral("unstaged"), before, now, &budget);
        if (c.oldSize < 0 && before.exists) {
            const QHash<QByteArray, qint64> s = m_reader->blobSizes({it->oid});
            c.oldSize = s.value(it->oid, -1);
        }
        view.incomplete |= !c.hasTextDiff;
        view.files << c;
    }

    for (const QString &p : *untracked) {
        if (inExcludedDirectory(p))
            continue;
        const FileState now = readState(p, &budget, true, {});
        if (!now.exists)
            continue;
        FileChange c = compare(p, QStringLiteral("untracked"), FileState{}, now, &budget);
        view.incomplete |= !c.hasTextDiff;
        view.files << c;
    }
    return view;
}

} // namespace licode
