// SPDX-License-Identifier: GPL-3.0-or-later
// SPDX-FileCopyrightText: 2026 Licode contributors

#include "mainwindow.h"

#include <KAboutData>
#include <KDBusService>
#include <KIconTheme>
#include <KLocalizedString>
#include <KWindowSystem>

#include <QApplication>
#include <QCommandLineParser>
#include <QDir>
#include <QFileInfo>
#include <QIcon>
#include <QPointer>
#include <QTimer>
#include <QWindow>

#include <cstdio>
#include <unistd.h>

int main(int argc, char **argv)
{
    if (::geteuid() == 0 && (qEnvironmentVariableIsSet("SUDO_USER") || qEnvironmentVariableIsSet("KDESU_USER"))) {
        std::fprintf(stderr, "licode-desktop: refusing to run as root through sudo/kdesu.\n");
        return EXIT_FAILURE;
    }

    KIconTheme::initTheme();
    QApplication app(argc, argv);
    KLocalizedString::setApplicationDomain("licode");

    KAboutData about(QStringLiteral("licode-desktop"),
                     i18n("Licode"),
                     QStringLiteral(LICODE_VERSION),
                     i18n("Supervised coding-agent client for the Liquid Desktop Environment"),
                     KAboutLicense::GPL_V3,
                     i18n("© 2026 Licode contributors"));
    about.setDesktopFileName(QStringLiteral("org.kde.licode"));
    const QIcon appIcon = QIcon::fromTheme(QStringLiteral("utilities-terminal"));
    about.setProgramLogo(appIcon);
    KAboutData::setApplicationData(about);
    QApplication::setWindowIcon(appIcon);

    QCommandLineParser parser;
    about.setupCommandLine(&parser);
    parser.addPositionalArgument(QStringLiteral("directory"), i18n("Project folder to open"), QStringLiteral("[directory]"));
    parser.process(app);
    about.processCommandLine(&parser);

    KDBusService service(KDBusService::Unique);

    auto *window = new licode::desktop::MainWindow;
    window->setAttribute(Qt::WA_DeleteOnClose);
    QPointer<licode::desktop::MainWindow> guard(window);

    QObject::connect(&service, &KDBusService::activateRequested, &app,
                     [guard](const QStringList &arguments, const QString &cwd) {
                         if (!guard)
                             return;
                         QCommandLineParser p;
                         p.addPositionalArgument(QStringLiteral("directory"), QString());
                         p.parse(arguments);
                         const QString arg = p.positionalArguments().value(0);
                         if (!arg.isEmpty()) {
                             const QString path = QDir(cwd).absoluteFilePath(arg);
                             if (QFileInfo(path).isDir())
                                 guard->openProject(path);
                         }
                         guard->show();
                         guard->raise();
                         if (guard->windowHandle())
                             KWindowSystem::activateWindow(guard->windowHandle());
                     });

    window->show();

    const QString initialDir = parser.positionalArguments().value(0);
    if (!initialDir.isEmpty()) {
        const QString absPath = QDir::current().absoluteFilePath(initialDir);
        if (QFileInfo(absPath).isDir()) {
            QTimer::singleShot(0, window, [guard, absPath]() {
                if (guard)
                    guard->openProject(absPath);
            });
        }
    }

    return app.exec();
}
