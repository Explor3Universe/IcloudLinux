// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <QAbstractListModel>
#include <QCollator>
#include <QTimer>
#include <QVariantMap>
#include <qqmlregistration.h>

class QDBusPendingCallWatcher;

// Files and folders for a view. New contents are merged into what is on the
// screen row by row, so a view can animate what really changed and keeps its
// place and selection.
class EntryModel : public QAbstractListModel
{
    Q_OBJECT
    QML_ANONYMOUS
    Q_PROPERTY(bool loading READ loading NOTIFY loadingChanged)
    Q_PROPERTY(bool ready READ ready NOTIFY readyChanged)
    Q_PROPERTY(QString error READ error NOTIFY errorChanged)
    Q_PROPERTY(int count READ rowCount NOTIFY countChanged)

public:
    enum Role { Id = Qt::UserRole + 1, Name, Path, Icon, Folder, Library, Size, Modified, Children, Pending, RestorePath, Expires };

    explicit EntryModel(QObject *parent = nullptr);

    int rowCount(const QModelIndex &parent = {}) const override;
    QVariant data(const QModelIndex &index, int role) const override;
    QHash<int, QByteArray> roleNames() const override;

    bool loading() const { return m_loading; }
    bool ready() const { return m_ready; } // has shown something at least once
    QString error() const { return m_error; }

    Q_INVOKABLE void refresh();
    Q_INVOKABLE QVariantMap get(int row) const;
    Q_INVOKABLE int rowOf(const QString &id) const;
    Q_INVOKABLE QStringList ids() const;
    // The entries with these ids (the keys of the map), in the order shown.
    Q_INVOKABLE QVariantList chosen(const QVariantMap &ids) const;

Q_SIGNALS:
    void loadingChanged();
    void readyChanged();
    void errorChanged();
    void countChanged();

protected:
    // The call that fetches the contents, as method and arguments.
    virtual std::pair<QString, QVariantList> request(bool refresh) const = 0;
    virtual void arrange(QList<QVariantMap> &entries) const;
    void load(bool refresh = false);
    void clear();
    void rearrange();

private:
    void finished(QDBusPendingCallWatcher *call);
    void merge(const QList<QVariantMap> &next);

    QList<QVariantMap> m_all;
    QList<QVariantMap> m_shown;
    QDBusPendingCallWatcher *m_call = nullptr;
    QString m_error;
    bool m_loading = false;
    bool m_ready = false;
    bool m_again = false;
    bool m_insisted = false; // the user asked for the latest
};

class FolderModel : public EntryModel
{
    Q_OBJECT
    QML_ELEMENT
    Q_PROPERTY(QString folder READ folder WRITE setFolder NOTIFY folderChanged)
    Q_PROPERTY(QString filter READ filter WRITE setFilter NOTIFY filterChanged)
    Q_PROPERTY(SortBy sortBy READ sortBy WRITE setSortBy NOTIFY sortByChanged)

public:
    enum SortBy { ByName, ByDate, BySize };
    Q_ENUM(SortBy)

    explicit FolderModel(QObject *parent = nullptr);

    QString folder() const { return m_folder; }
    void setFolder(const QString &id);
    QString filter() const { return m_filter; }
    void setFilter(const QString &filter);
    SortBy sortBy() const { return m_sortBy; }
    void setSortBy(SortBy sortBy);

Q_SIGNALS:
    void folderChanged();
    void filterChanged();
    void sortByChanged();

protected:
    std::pair<QString, QVariantList> request(bool refresh) const override;
    void arrange(QList<QVariantMap> &entries) const override;

private:
    QString m_folder;
    QString m_filter;
    SortBy m_sortBy = ByName;
    QCollator m_collator;
};

class RecentModel : public EntryModel
{
    Q_OBJECT
    QML_ELEMENT
    Q_PROPERTY(int limit MEMBER m_limit)
    // Asks for nothing until someone looks.
    Q_PROPERTY(bool active READ active WRITE setActive NOTIFY activeChanged)

public:
    explicit RecentModel(QObject *parent = nullptr);
    bool active() const { return m_active; }
    void setActive(bool active);

Q_SIGNALS:
    void activeChanged();

protected:
    std::pair<QString, QVariantList> request(bool refresh) const override;

private:
    int m_limit = 12;
    bool m_active = true;
    QTimer m_settle;
};

class TrashModel : public EntryModel
{
    Q_OBJECT
    QML_ELEMENT

public:
    explicit TrashModel(QObject *parent = nullptr);

protected:
    std::pair<QString, QVariantList> request(bool refresh) const override;
    void arrange(QList<QVariantMap> &entries) const override;
};
