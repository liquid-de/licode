// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 Licode contributors

#include "runtimeversion.h"

#include "claude/claudeprobe.h"
#include "claude/claudeversion.h"
#include "codex/codexprobe.h"
#include "codex/codexversion.h"

namespace licode {

QString versionStatusName(VersionStatus status)
{
    switch (status) {
    case VersionStatus::Verified:
        return QStringLiteral("verified");
    case VersionStatus::Unverified:
        return QStringLiteral("unverified");
    case VersionStatus::Refused:
        break;
    }
    return QStringLiteral("refused");
}

VersionStatus classifyVersion(int major, int minor, int patch, const QStringList &verified)
{
    VersionStatus best = VersionStatus::Refused;
    for (const QString &v : verified) {
        const QStringList parts = v.split(QLatin1Char('.'));
        if (parts.size() != 3)
            continue;
        const int vMajor = parts[0].toInt(), vMinor = parts[1].toInt(), vPatch = parts[2].toInt();
        if (vMajor != major || vMinor != minor)
            continue;
        if (vPatch == patch)
            return VersionStatus::Verified;
        if (vPatch < patch)
            best = VersionStatus::Unverified;
    }
    return best;
}

RuntimeVersionCheck checkRuntimeVersion(Runtime runtime, const QString &executable, const QProcessEnvironment &env,
                                        int timeoutMs)
{
    RuntimeVersionCheck c;
    if (runtime == Runtime::Gemini || runtime == Runtime::Local) {
        c.text = QStringLiteral("openai-compat");
        c.status = VersionStatus::Verified;
        return c;
    }
    if (runtime == Runtime::Codex) {
        c.verified = codexTestedVersions();
        const CodexVersionProbe ver = probeCodexVersion(executable, timeoutMs, env);
        c.error = ver.error;
        if (ver.version) {
            c.text = ver.version->text();
            c.status = classifyVersion(ver.version->major, ver.version->minor, ver.version->patch, c.verified);
        }
    } else {
        c.verified = claudeTestedVersions();
        const ClaudeVersionProbe ver = probeClaudeVersion(executable, timeoutMs, env);
        c.error = ver.error;
        if (ver.version) {
            c.text = ver.version->text();
            c.status = classifyVersion(ver.version->major, ver.version->minor, ver.version->patch, c.verified);
        }
    }
    if (c.text.isEmpty() && c.error.isEmpty())
        c.error = QStringLiteral("no version in its output");
    return c;
}

QString unverifiedVersionNotice(Runtime runtime, const QString &version, const QStringList &verified)
{
    return QStringLiteral("%1 %2 is not verified with Licode %3 (verified: %4)")
        .arg(runtimeTitle(runtime), version, QStringLiteral(LICODE_VERSION), verified.join(QStringLiteral(", ")));
}

} // namespace licode
