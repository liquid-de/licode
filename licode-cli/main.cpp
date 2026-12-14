// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 Licode contributors

#include "arguments.h"
#include "doctor.h"
#include "exitcode.h"
#include "headless.h"
#include "interactive.h"
#include "output.h"

#include <QCoreApplication>


using namespace licode;
using namespace licode::cli;

int main(int argc, char **argv)
{
    QCoreApplication app(argc, argv);
    QCoreApplication::setApplicationName(QStringLiteral("licode"));
    QCoreApplication::setApplicationVersion(QStringLiteral(LICODE_VERSION));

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
    }
    return ExitFailure;
}
