// SPDX-License-Identifier: GPL-3.0-or-later
//
// Shows a component of the shared module in a bare window, or a window from a
// .qml file, and saves pictures of it: for screenshots, and for looking at the
// design without a desktop.
//
//     preview WidgetView 420x560 "1500:first.png 4000:later.png" ["js expression at 2000 ms"]
//     preview ../src/app/Main.qml 1000x640 "1500:app.png"
#include <KLocalizedQmlContext>
#include <KLocalizedString>

#include <QApplication>
#include <QQmlComponent>
#include <QQmlContext>
#include <QQmlEngine>
#include <QQmlExpression>
#include <QQuickWindow>
#include <QTimer>
#include <QUrl>

using namespace Qt::StringLiterals;

int main(int argc, char *argv[])
{
    QApplication app(argc, argv);
    KLocalizedString::setApplicationDomain("linuxicloud");
    const QStringList arguments = app.arguments();
    const QStringList size = arguments.value(2, u"420x560"_s).split(u'x');

    QQmlEngine engine;
    engine.rootContext()->setContextObject(new KLocalizedQmlContext(&engine));
    QQmlComponent component(&engine);
    if (arguments.value(1).endsWith(u".qml"_s)) {
        component.loadUrl(QUrl::fromLocalFile(arguments[1]));
    } else {
        component.setData(uR"(
            import QtQuick
            import org.kde.kirigami as Kirigami
            import io.github.explor3universe.linuxicloud
            Window {
                visible: true
                color: Kirigami.Theme.backgroundColor
                property alias view: view
                %1 { id: view; anchors.fill: parent }
            })"_s.arg(arguments.value(1)).toUtf8(), {});
    }
    QObject *root = component.create();
    auto *shown = qobject_cast<QQuickWindow *>(root);
    if (!shown) {
        qCritical().noquote() << component.errorString();
        return 1;
    }
    QQuickWindow &window = *shown;
    window.resize(size[0].toInt(), size[1].toInt());

    int last = 0;
    for (const QString &shot : arguments.value(3).split(u' ', Qt::SkipEmptyParts)) {
        const int at = shot.section(u':', 0, 0).toInt();
        last = std::max(last, at);
        QTimer::singleShot(at, &window, [&window, file = shot.section(u':', 1)] { window.grabWindow().save(file); });
    }
    if (arguments.size() > 4) {
        QTimer::singleShot(2000, root, [&] {
            QQmlExpression expression(qmlContext(root), root, arguments[4]);
            expression.evaluate();
            if (expression.hasError())
                qWarning().noquote() << expression.error().toString();
        });
    }
    QTimer::singleShot(last + 100, &app, &QCoreApplication::quit);
    return app.exec();
}
