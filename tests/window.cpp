// SPDX-License-Identifier: GPL-3.0-or-later
//
// Uses the window like a person would, with mouse and keyboard. Started by
// integration.py, which provides the daemon and a drive with these files:
// 200 files "file 0.txt" …, and the folders "folder" and "Pages".
//
//     window ../src/app/Main.qml [directory for pictures]
#include <KLocalizedQmlContext>
#include <KLocalizedString>

#include <QApplication>
#include <QQmlComponent>
#include <QQmlContext>
#include <QQmlEngine>
#include <QQuickItem>
#include <QQuickWindow>
#include <QStyleHints>
#include <QtTest>

using namespace Qt::StringLiterals;

class WindowTest : public QObject
{
    Q_OBJECT
public:
    QString file;
    QString pictures;

private:
    QQmlEngine m_engine;
    QQuickWindow *m_window = nullptr;

    static QList<QQuickItem *> all(QQuickItem *root, const char *type)
    {
        QList<QQuickItem *> found;
        for (QQuickItem *child : root->childItems()) {
            if (QByteArrayView(child->metaObject()->className()).startsWith(type))
                found.append(child);
            found += all(child, type);
        }
        return found;
    }
    QQuickItem *one(const char *type) { return all(m_window->contentItem(), type).value(0); }
    QObject *selection() { return one("EntryView")->property("selection").value<QObject *>(); }
    int selected() { return selection()->property("count").toInt(); }
    QObject *model() { return one("EntryView")->property("model").value<QObject *>(); }
    int count() { return model()->property("count").toInt(); }
    QStringList trail()
    {
        QStringList names;
        for (const QVariant &step : one("Breadcrumbs")->property("trail").toList())
            names.append(step.toMap()[u"name"_s].toString());
        return names;
    }

    QQuickItem *tile(const QString &name)
    {
        for (QQuickItem *item : all(one("EntryView"), "EntryItem")) {
            if (item->isVisible() && item->property("name") == name)
                return item;
        }
        return nullptr;
    }
    void click(const QString &name, Qt::KeyboardModifiers modifiers = {}, Qt::MouseButton button = Qt::LeftButton)
    {
        QQuickItem *item = tile(name);
        QVERIFY2(item, qPrintable(name));
        QTest::mouseClick(m_window, button, modifiers,
                          item->mapToScene(QPointF(item->width() / 2, item->height() / 2)).toPoint());
        QTest::qWait(QGuiApplication::styleHints()->mouseDoubleClickInterval() + 50);
    }
    void picture(const QString &name)
    {
        if (!pictures.isEmpty())
            m_window->grabWindow().save(pictures + u'/' + name + u".png"_s);
    }

    // Everything the view shows is what the model has, in its place, and can
    // be seen.
    void checkTiles()
    {
        QTest::qWait(500); // for the animations
        QSet<QPoint> places;
        for (QQuickItem *item : all(one("EntryView"), "EntryItem")) {
            if (!item->isVisible())
                continue;
            const QString name = item->property("name").toString();
            QVERIFY2(item->opacity() == 1, qPrintable(name + u" has opacity %1"_s.arg(item->opacity())));
            QVariantMap entry;
            QMetaObject::invokeMethod(model(), "get", Q_RETURN_ARG(QVariantMap, entry),
                                      Q_ARG(int, item->property("index").toInt()));
            QCOMPARE(name, entry[u"name"_s].toString());
            const QPoint place = item->position().toPoint();
            QVERIFY2(!places.contains(place), qPrintable(name + u" lies on another one"_s));
            places.insert(place);
        }
        QVERIFY(!places.isEmpty() || count() == 0);
    }

private Q_SLOTS:
    void initTestCase()
    {
        m_engine.rootContext()->setContextObject(new KLocalizedQmlContext(&m_engine));
        QQmlComponent component(&m_engine, QUrl::fromLocalFile(file));
        m_window = qobject_cast<QQuickWindow *>(component.create());
        QVERIFY2(m_window, qPrintable(component.errorString()));
        m_window->resize(1000, 640);
        m_window->requestActivate();
        QTRY_VERIFY_WITH_TIMEOUT(one("EntryView") && count() == 202, 10000);
        checkTiles();
        picture(u"grid"_s);
    }

    void keyboardWorksFromTheStart()
    {
        QTest::keyClick(m_window, Qt::Key_A, Qt::ControlModifier);
        QCOMPARE(selected(), 202);
        QTest::keyClick(m_window, Qt::Key_Escape);
        QCOMPARE(selected(), 0);
        QTest::keyClick(m_window, Qt::Key_End);
        QCOMPARE(selected(), 1);
        checkTiles();
        QTest::keyClick(m_window, Qt::Key_Home);
        checkTiles();
        QTest::keyClick(m_window, Qt::Key_Right);
        QTest::keyClick(m_window, Qt::Key_Right, Qt::ShiftModifier);
        QCOMPARE(selected(), 2);
        QTest::keyClick(m_window, Qt::Key_Escape);
    }

    void clicksSelect()
    {
        click(u"file 1.txt"_s);
        QCOMPARE(selected(), 1);
        click(u"file 3.txt"_s, Qt::ControlModifier);
        QCOMPARE(selected(), 2);
        picture(u"selection"_s);
        click(u"file 1.txt"_s);
        click(u"file 6.txt"_s, Qt::ShiftModifier);
        QCOMPARE(selected(), 6);
        QTest::keyClick(m_window, Qt::Key_Escape);
    }

    void foldersAndBack()
    {
        click(u"file 1.txt"_s);
        QTest::keyClick(m_window, Qt::Key_Backspace); // nowhere to go from here
        QCOMPARE(trail().size(), 1);
        click(u"folder"_s);
        QTest::keyClick(m_window, Qt::Key_Return);
        QTRY_COMPARE(count(), 1);
        QCOMPARE(trail().size(), 2);
        click(u"inside.txt"_s);
        QTest::keyClick(m_window, Qt::Key_Left, Qt::AltModifier);
        QTRY_COMPARE(count(), 202);
        QCOMPARE(trail().size(), 1);
        QTest::keyClick(m_window, Qt::Key_Right, Qt::AltModifier);
        QTRY_COMPARE(count(), 1);
        QTest::keyClick(m_window, Qt::Key_Up, Qt::AltModifier);
        QTRY_COMPARE(count(), 202);
        checkTiles();
    }

    void filterAndSort()
    {
        click(u"file 1.txt"_s);
        model()->setProperty("filter", u"19"_s);
        QCOMPARE(count(), 12);
        checkTiles();
        QTRY_COMPARE(selected(), 0); // what is not shown is not selected
        model()->setProperty("filter", u"zzz"_s);
        checkTiles();
        model()->setProperty("filter", QString());
        QCOMPARE(count(), 202);
        checkTiles();
        for (const int order : {2, 0, 1, 0}) {
            model()->setProperty("sortBy", order);
            checkTiles();
        }
    }

    void deletingLeavesTheOthersAlone()
    {
        for (const QString &name : {u"file 2.txt"_s, u"file 5.txt"_s, u"file 7.txt"_s}) {
            click(name);
            QTest::keyClick(m_window, Qt::Key_Delete);
        }
        QTRY_COMPARE_WITH_TIMEOUT(count(), 199, 10000);
        checkTiles();
        QTest::keyClick(m_window, Qt::Key_End);
        checkTiles();
        QTest::keyClick(m_window, Qt::Key_Home);
        checkTiles();
    }

    void applicationFoldersStay()
    {
        click(u"Pages"_s);
        QCOMPARE(selection()->property("editable").toBool(), false);
        QTest::keyClick(m_window, Qt::Key_Delete);
        QTest::qWait(600);
        QCOMPARE(count(), 199);
        QTest::keyClick(m_window, Qt::Key_Escape);
    }

    void listLooksRight()
    {
        one("EntryView")->setProperty("grid", false);
        checkTiles();
        picture(u"list"_s);
        one("EntryView")->setProperty("grid", true);
        checkTiles();
    }

    void everyPageOpens()
    {
        for (const QString &page : {u"recent"_s, u"transfers"_s, u"trash"_s, u"settings"_s, u"files"_s}) {
            m_window->setProperty("page", page);
            QTest::qWait(900);
            picture(page);
        }
    }

    void smallestWindow()
    {
        m_window->resize(m_window->minimumSize());
        QTest::qWait(300);
        for (const char *type : {"PushButton", "IconButton", "Breadcrumbs"}) {
            for (QQuickItem *item : all(one("FilesPage"), type)) {
                if (item->isVisible())
                    QVERIFY(item->mapToScene(QPointF(item->width(), 0)).x() <= m_window->width());
            }
        }
        picture(u"small"_s);
    }
};

int main(int argc, char *argv[])
{
    QApplication app(argc, argv);
    app.setOrganizationName(u"linuxicloud-test"_s);
    KLocalizedString::setApplicationDomain("linuxicloud");
    WindowTest test;
    test.file = app.arguments().value(1);
    test.pictures = app.arguments().value(2);
    return QTest::qExec(&test, QStringList{u"window"_s});
}

#include "window.moc"
