// SPDX-License-Identifier: GPL-3.0-or-later
#include "version.h"

#include <KLocalizedQmlContext>
#include <KLocalizedString>

#include <QApplication>
#include <QCommandLineParser>
#include <QDBusConnection>
#include <QDBusMessage>
#include <QIcon>
#include <QQmlApplicationEngine>
#include <QQmlContext>
#include <QQuickStyle>
#include <QQuickWindow>

using namespace Qt::StringLiterals;

namespace {

const QString kService = u"io.github.Explor3Universe.LinuxIcloud.App"_s;
const QString kPath = u"/"_s;

} // namespace

// Lets a second start bring up the window of the first one.
class Activation : public QObject
{
    Q_OBJECT
    Q_CLASSINFO("D-Bus Interface", "io.github.Explor3Universe.LinuxIcloud.App")
public Q_SLOTS:
    void Show(const QString &page, const QString &token)
    {
        if (!token.isEmpty())
            qputenv("XDG_ACTIVATION_TOKEN", token.toUtf8());
        Q_EMIT requested(page);
    }
Q_SIGNALS:
    void requested(const QString &page);
};

int main(int argc, char *argv[])
{
    if (qEnvironmentVariableIsEmpty("QT_QUICK_CONTROLS_STYLE"))
        QQuickStyle::setStyle(u"org.kde.desktop"_s);
    QApplication app(argc, argv);
    app.setApplicationName(u"linuxicloud"_s);
    app.setOrganizationName(u"linuxicloud"_s);
    app.setApplicationVersion(QStringLiteral(LINUXICLOUD_VERSION_STRING));
    app.setDesktopFileName(u"io.github.Explor3Universe.LinuxIcloud"_s);
    app.setWindowIcon(QIcon::fromTheme(app.desktopFileName(), QIcon::fromTheme(u"folder-cloud"_s)));
    KLocalizedString::setApplicationDomain("linuxicloud");
    app.setApplicationDisplayName(i18n("iCloud Drive"));

    QCommandLineParser parser;
    const QCommandLineOption page(u"page"_s, i18n("Open at a page: files, recent, trash, transfers or settings"),
                                  u"page"_s, u"files"_s);
    parser.addOption(page);
    parser.addHelpOption();
    parser.addVersionOption();
    parser.process(app);

    Activation activation;
    QDBusConnection bus = QDBusConnection::sessionBus();
    if (!bus.registerService(kService)) {
        auto show = QDBusMessage::createMethodCall(kService, kPath, kService, u"Show"_s);
        show << parser.value(page) << qEnvironmentVariable("XDG_ACTIVATION_TOKEN");
        bus.call(show);
        return 0;
    }
    bus.registerObject(kPath, &activation, QDBusConnection::ExportAllSlots);

    QQmlApplicationEngine engine;
    engine.rootContext()->setContextObject(new KLocalizedQmlContext(&engine));
    engine.setInitialProperties({{u"page"_s, parser.value(page)}});
    engine.loadFromModule("io.github.explor3universe.linuxicloud.app", "Main");
    if (engine.rootObjects().isEmpty())
        return 1;
    auto *window = qobject_cast<QQuickWindow *>(engine.rootObjects().constFirst());
    QObject::connect(&activation, &Activation::requested, window, [window](const QString &page) {
        window->setProperty("page", page);
        window->show();
        window->raise();
        window->requestActivate();
    });
    return app.exec();
}

#include "main.moc"
