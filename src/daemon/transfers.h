// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "library.h"

#include <QTimer>

namespace icloud {

struct Transfer {
    enum Kind { Upload, Download };
    enum State {
        Queued,
        Running,
        Waiting, // for the network, or until the next attempt
        Failed, // needs the user
        Done,
    };

    quint64 id = 0;
    Kind kind = Upload;
    State state = Queued;
    QString name;
    QString item; // id in iCloud, once known
    QString file; // on this computer, for downloads
    qint64 total = 0;
    qint64 done = 0;
    std::optional<Error> error;
};

// Everything on its way to or from iCloud. A transfer the network interrupts
// goes on by itself when the network is back.
class Transfers : public QObject
{
    Q_OBJECT
public:
    Transfers(DriveApi &drive, HttpClient &http, Library &library);
    ~Transfers() override;

    void upload(const QStringList &files, const QString &folderId);
    void download(const QStringList &ids, const QString &directory);

    void cancel(quint64 id);
    void retry(quint64 id);
    void clearFinished();
    // The network or the session is back.
    void resume();
    // Nothing of this concerns the next account.
    void forget();
    void stop();

    QList<Transfer> all() const;

public Q_SLOTS:
    void sendDraft(const QString &id);
    void forgetDraft(const QString &id);

Q_SIGNALS:
    void changed(const icloud::Transfer &transfer);
    void removed(quint64 id);

private:
    struct Job {
        Transfer info;
        std::function<Result<void>(Job &)> work;
        CancelPtr cancel; // of the latest start
        CancelPtr active; // of the run under way
        std::mutex running; // a restart waits for the run before it
        QString draft; // id in the library
        QString attempt; // the document it may have become when the answer got lost
        std::optional<UploadReceipt> receipt; // see UploadJob
        unsigned receiptRevision = 0; // of the draft it is for
        int attempts = 0;
        qint64 reported = 0;
        std::chrono::steady_clock::time_point reportedAt;
    };
    using JobPtr = std::shared_ptr<Job>;

    JobPtr add(Transfer::Kind kind, const QString &name, qint64 total,
               std::function<Result<void>(Job &)> work, const QString &draft = {});
    void start(const JobPtr &job);
    void run(const JobPtr &job, const CancelPtr &cancel);
    JobPtr find(const std::function<bool(const Job &)> &matches) const;
    QList<JobPtr> inState(Transfer::State state) const;
    void progress(Job &job, qint64 done);
    void setState(const JobPtr &job, Transfer::State state, std::optional<Error> error = {});
    void remove(const JobPtr &job);
    void prune();

    void planUpload(const QString &file, const QString &folderId);
    void planDownload(const Entry &entry, const QString &directory);
    Result<void> runDraft(Job &job);
    Result<void> runUpload(Job &job, const QString &file, const QString &folderId);
    Result<void> runDownload(Job &job, const Item &item, const QString &directory);
    Result<void> copyDraft(Job &job, const DraftPtr &draft, const QString &name, const QString &directory);

    DriveApi &m_drive;
    HttpClient &m_http;
    Library &m_library;

    mutable std::mutex m_mutex;
    QList<JobPtr> m_jobs;
    quint64 m_lastId = 0;
    QHash<QString, QTimer *> m_settling; // drafts closed a moment ago
    QThreadPool m_pool;
    QThreadPool m_planner;
    std::atomic_bool m_stopping = false;
};

} // namespace icloud

Q_DECLARE_METATYPE(icloud::Transfer)
