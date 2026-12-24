// SPDX-License-Identifier: GPL-3.0-or-later
#include "dbusinterface.h"
#include "systemd.h"
#include "version.h"

#include <KLocalizedString>

#include <QCommandLineParser>
#include <QCoreApplication>
#include <QDBusConnection>
#include <QDir>
#include <QLockFile>
#include <QSocketNotifier>
#include <QStandardPaths>

#include <csignal>
#include <memory>

#include <sys/resource.h>
#include <sys/signalfd.h>
#include <unistd.h>

using namespace Qt::StringLiterals;

int main(int argc, char *argv[])
{
    // Before any thread exists, so that all of them inherit it.
    sigset_t quitSignals;
    sigemptyset(&quitSignals);
    sigaddset(&quitSignals, SIGINT);
    sigaddset(&quitSignals, SIGTERM);
    sigaddset(&quitSignals, SIGHUP);
    pthread_sigmask(SIG_BLOCK, &quitSignals, nullptr);
    std::signal(SIGPIPE, SIG_IGN);

    QCoreApplication app(argc, argv);
    app.setApplicationName(u"linuxicloud-daemon"_s);
    app.setApplicationVersion(QStringLiteral(LINUXICLOUD_VERSION_STRING));
    KLocalizedString::setApplicationDomain("linuxicloud");

    QCommandLineParser parser;
    parser.setApplicationDescription(u"iCloud Drive for the desktop: background service"_s);
    parser.addHelpOption();
    parser.addVersionOption();
    parser.process(app);

    QSocketNotifier quit(::signalfd(-1, &quitSignals, SFD_CLOEXEC), QSocketNotifier::Read);
    QObject::connect(&quit, &QSocketNotifier::activated, &app, &QCoreApplication::quit);

    // Before touching any file: two of these would take each other's away.
    QLockFile lock(QStandardPaths::writableLocation(QStandardPaths::GenericStateLocation) + u"/linuxicloud.lock"_s);
    QDir().mkpath(QFileInfo(lock.fileName()).path());
    lock.setStaleLockTime(0);
    if (!lock.tryLock()) {
        qCritical("Another linuxicloud-daemon is running already");
        return 1;
    }

    // Open files here are other programs' open files, and there may be many.
    if (rlimit files; ::getrlimit(RLIMIT_NOFILE, &files) == 0) {
        files.rlim_cur = files.rlim_max;
        ::setrlimit(RLIMIT_NOFILE, &files);
    }

    QDBusConnection bus = QDBusConnection::sessionBus();
    icloud::DBusInterface::registerTypes();
    icloud::Service service;
    auto interface = std::make_unique<icloud::DBusInterface>(service);
    if (!bus.registerObject(u"/io/github/Explor3Universe/LinuxIcloud"_s, &service)
        || !bus.registerService(icloud::kAppId)) {
        qCritical("The name on the session bus is taken");
        return 1;
    }
    service.start();
    icloud::systemd::startWatchdog(&app);
    const int code = app.exec();

    // Calls still being answered need the service, and may be waiting for it.
    bus.unregisterObject(u"/io/github/Explor3Universe/LinuxIcloud"_s);
    service.stop();
    interface.reset();
    return code;
}
