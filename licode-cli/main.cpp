// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 Licode contributors

#include "appserver.h"
#include "arguments.h"
#include "doctor.h"
#include "exitcode.h"
#include "headless.h"
#include "importcmd.h"
#include "interactive.h"
#include "output.h"

#include <QCoreApplication>
#include <QDir>
#include <QFileInfo>
#include <QProcess>
#include <QStandardPaths>


using namespace licode;
using namespace licode::cli;

int main(int argc, char **argv)
{
    QCoreApplication app(argc, argv);
    QCoreApplication::setApplicationName(QStringLiteral("licode"));
    QCoreApplication::setApplicationVersion(QStringLiteral(LICODE_VERSION));

    if (app.arguments().value(1) == QLatin1String("session"))
        return runSessionCommand(app.arguments().mid(2));

    const Request req = parseArguments(app.arguments().mid(1));
    if (!req.error.isEmpty()) {
        diagnostic(req.error);
        diagnosticRaw(QStringLiteral("Run 'licode --help' for usage.\n"));
        return ExitInvalidArguments;
    }

    switch (req.kind) {
    case Request::Kind::Help:
        writeStdout(usageText().toUtf8());
        return ExitSuccess;
    case Request::Kind::Version:
        writeStdout(QByteArrayLiteral("licode " LICODE_VERSION "\n"));
        return ExitSuccess;
    case Request::Kind::Doctor:
        return runDoctor(req);
    case Request::Kind::Print:
        return runHeadless(req);
    case Request::Kind::Interactive:
        return runInteractive(req);
    case Request::Kind::AppServer:
        return runAppServer(req);
    case Request::Kind::Import:
        return runImport(req);
    case Request::Kind::Desktop: {
        const QString sibling = QCoreApplication::applicationDirPath() + QStringLiteral("/licode-desktop");
        const QString exe = QFileInfo(sibling).isExecutable()
            ? sibling
            : QStandardPaths::findExecutable(QStringLiteral("licode-desktop"));
        if (exe.isEmpty()) {
            diagnostic(QStringLiteral("licode-desktop executable was not found"));
            return ExitBackendUnavailable;
        }
        const QString targetDir = req.directory.isEmpty() ? QDir::currentPath() : QDir(req.directory).absolutePath();
        if (!QProcess::startDetached(exe, {targetDir})) {
            diagnostic(QStringLiteral("could not launch %1").arg(exe));
            return ExitFailure;
        }
        return ExitSuccess;
    }
    }
    return ExitFailure;
}
