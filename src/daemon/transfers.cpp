// SPDX-License-Identifier: GPL-3.0-or-later
#include "transfers.h"

#include "names.h"

#include <QDateTime>
#include <QFile>
#include <QFileInfo>
#include <QLoggingCategory>

#include <algorithm>

using namespace Qt::StringLiterals;
using namespace std::chrono_literals;

namespace icloud {

Q_LOGGING_CATEGORY(lcTransfers, "linuxicloud.transfers", QtInfoMsg)

namespace {

constexpr int kParallel = 3;
constexpr int kFinishedKept = 20;
// Editors like to write a file more than once when saving.
constexpr auto kSettle = 800ms;
constexpr auto kReportEvery = 150ms;
constexpr auto kFirstRetry = 5s;
constexpr auto kLastRetry = 5min;

QString freeName(const QDir &directory, const QString &name)
{
    QString candidate = name;
    for (int number = 2; QFileInfo::exists(directory.filePath(candidate)); ++number)
        candidate = numberedName(name, number);
    return candidate;
}

} // namespace

Transfers::Transfers(DriveApi &drive, HttpClient &http, Library &library)
    : m_drive(drive), m_http(http), m_library(library)
{
    qRegisterMetaType<Transfer>();
    m_pool.setMaxThreadCount(kParallel);
    m_planner.setMaxThreadCount(1);
    connect(&library, &Library::draftReady, this, &Transfers::sendDraft);
    connect(&library, &Library::draftGone, this, &Transfers::forgetDraft);
}

Transfers::~Transfers()
{
    stop();
}

void Transfers::stop()
{
    m_stopping = true;
    {
        std::lock_guard lock(m_mutex);
        for (const JobPtr &job : std::as_const(m_jobs))
            job->cancel->cancel();
    }
    m_planner.clear();
    m_planner.waitForDone();
    m_pool.clear();
    m_pool.waitForDone();
}

QList<Transfer> Transfers::all() const
{
    std::lock_guard lock(m_mutex);
    QList<Transfer> list;
    for (const JobPtr &job : m_jobs)
        list.append(job->info);
    return list;
}

// ── Queue ───────────────────────────────────────────────────────────────

Transfers::JobPtr Transfers::add(Transfer::Kind kind, const QString &name, qint64 total,
                                 std::function<Result<void>(Job &)> work, const QString &draft)
{
    auto job = std::make_shared<Job>();
    job->info.kind = kind;
    job->info.name = name;
    job->info.total = total;
    job->work = std::move(work);
    job->draft = draft;
    {
        std::lock_guard lock(m_mutex);
        job->info.id = ++m_lastId;
        m_jobs.append(job);
    }
    start(job);
    return job;
}

void Transfers::start(const JobPtr &job)
{
    if (m_stopping)
        return;
    const auto cancel = std::make_shared<CancelToken>();
    {
        std::lock_guard lock(m_mutex);
        if (job->cancel)
            job->cancel->cancel();
        job->cancel = cancel;
        job->info.done = 0;
        job->reported = 0;
    }
    setState(job, Transfer::Queued);
    m_pool.start([this, job, cancel] { run(job, cancel); });
}

void Transfers::run(const JobPtr &job, const CancelPtr &cancel)
{
    std::lock_guard running(job->running);
    if (cancel->cancelled())
        return;
    job->active = cancel;
    setState(job, Transfer::Running);
    const Result<void> result = job->work(*job);
    if (m_stopping)
        return;
    if (result) {
        progress(*job, job->info.total);
        setState(job, Transfer::Done);
        prune();
        return;
    }

    const Error error = result.error();
    if (error.code == Errc::Cancelled) {
        // Whoever cancelled takes care of the rest. Otherwise the file turned
        // out not to be ready, and will announce itself again.
        if (!cancel->cancelled())
            remove(job);
        return;
    }
    if (!error.transient() && error.code != Errc::SignedOut) {
        qCWarning(lcTransfers) << "Failed:" << job->info.name << error.message;
        setState(job, Transfer::Failed, error);
        return;
    }
    qCInfo(lcTransfers) << "Interrupted:" << job->info.name << error.message;
    setState(job, Transfer::Waiting, error);
    const auto delay = std::max(
        std::min<std::chrono::seconds>(kFirstRetry * (1 << std::min(job->attempts++, 6)), kLastRetry),
        std::chrono::seconds(error.retryAfter));
    QMetaObject::invokeMethod(this, [this, job, delay] {
        QTimer::singleShot(delay, this, [this, job] {
            if (inState(Transfer::Waiting).contains(job))
                start(job);
        });
    });
}

void Transfers::progress(Job &job, qint64 done)
{
    const auto now = std::chrono::steady_clock::now();
    Transfer copy;
    {
        std::lock_guard lock(m_mutex);
        job.info.done = std::min(done, job.info.total);
        if (now - job.reportedAt < kReportEvery || job.info.done == job.reported)
            return;
        job.reportedAt = now;
        job.reported = job.info.done;
        copy = job.info;
    }
    Q_EMIT changed(copy);
}

void Transfers::setState(const JobPtr &job, Transfer::State state, std::optional<Error> error)
{
    Transfer copy;
    {
        std::lock_guard lock(m_mutex);
        job->info.state = state;
        job->info.error = std::move(error);
        copy = job->info;
        if (!m_jobs.contains(job))
            return;
    }
    Q_EMIT changed(copy);
}

void Transfers::remove(const JobPtr &job)
{
    {
        std::lock_guard lock(m_mutex);
        job->cancel->cancel();
        if (!m_jobs.removeOne(job))
            return;
    }
    Q_EMIT removed(job->info.id);
}

Transfers::JobPtr Transfers::find(const std::function<bool(const Job &)> &matches) const
{
    std::lock_guard lock(m_mutex);
    const auto found = std::ranges::find_if(m_jobs, [&matches](const JobPtr &job) { return matches(*job); });
    return found == m_jobs.cend() ? nullptr : *found;
}

QList<Transfers::JobPtr> Transfers::inState(Transfer::State state) const
{
    std::lock_guard lock(m_mutex);
    QList<JobPtr> jobs;
    std::ranges::copy_if(m_jobs, std::back_inserter(jobs),
                         [state](const JobPtr &job) { return job->info.state == state; });
    return jobs;
}

void Transfers::prune()
{
    const QList<JobPtr> finished = inState(Transfer::Done);
    for (qsizetype i = 0; i + kFinishedKept < finished.size(); ++i)
        remove(finished[i]);
}

void Transfers::clearFinished()
{
    for (const JobPtr &job : inState(Transfer::Done))
        remove(job);
}

void Transfers::cancel(quint64 id)
{
    const JobPtr job = find([id](const Job &job) { return job.info.id == id; });
    if (!job)
        return;
    if (!job->draft.isEmpty() && !inState(Transfer::Done).contains(job) && !inState(Transfer::Failed).contains(job)) {
        // The only copy of what was written to the drive. Keep the file, leave
        // it to the user when to send it. Cancelling once more hides it here;
        // the next start of the daemon will try again.
        job->cancel->cancel();
        setState(job, Transfer::Failed, Error{Errc::Cancelled, u"cancelled"_s});
        return;
    }
    remove(job);
}

void Transfers::retry(quint64 id)
{
    const JobPtr job = find([id](const Job &job) {
        return job.info.id == id
            && (job.info.state == Transfer::Failed || job.info.state == Transfer::Waiting);
    });
    if (job) {
        job->attempts = 0;
        start(job);
    }
}

void Transfers::forget()
{
    QList<JobPtr> jobs;
    {
        std::lock_guard lock(m_mutex);
        jobs = m_jobs;
    }
    for (const JobPtr &job : std::as_const(jobs))
        remove(job);
}

void Transfers::resume()
{
    for (const JobPtr &job : inState(Transfer::Waiting)) {
        job->attempts = 0;
        start(job);
    }
}

// ── Drafts ──────────────────────────────────────────────────────────────

void Transfers::sendDraft(const QString &id)
{
    QTimer *&timer = m_settling[id];
    if (!timer) {
        timer = new QTimer(this);
        timer->setSingleShot(true);
        connect(timer, &QTimer::timeout, this, [this, id] {
            if (QTimer *timer = m_settling.take(id))
                timer->deleteLater();
            const auto entry = m_library.entry(id);
            if (!entry || !entry->draft)
                return;
            const JobPtr pending = find([&](const Job &job) {
                return job.info.state != Transfer::Done && (job.draft == id || job.draft == entry->item.id);
            });
            if (pending) {
                // What is under way is outdated already.
                {
                    std::lock_guard lock(m_mutex);
                    pending->info.name = entry->name;
                    pending->info.total = entry->size();
                }
                start(pending);
                return;
            }
            add(Transfer::Upload, entry->name, entry->size(), [this](Job &job) { return runDraft(job); },
                entry->item.id);
        });
    }
    timer->start(kSettle);
}

void Transfers::forgetDraft(const QString &id)
{
    if (QTimer *timer = m_settling.take(id)) {
        timer->stop(); // it may be due in this very moment
        timer->deleteLater();
    }
    const JobPtr job = find([&id](const Job &job) {
        return job.draft == id && job.info.state != Transfer::Done;
    });
    if (job)
        remove(job);
}

Result<void> Transfers::runDraft(Job &job)
{
    const auto prepared = m_library.prepareToSend(job.draft);
    if (!prepared)
        return fail(prepared.error());
    if (!*prepared) {
        const auto entry = m_library.entry(job.draft);
        if (entry && !entry->unsent())
            return {}; // it is there already
        return fail(Errc::Cancelled, u"nothing to send now"_s);
    }
    const Library::Sending &sending = **prepared;

    UploadJob upload;
    upload.file = sending.draft->file;
    upload.name = sending.item.name;
    upload.folder = folderFromId(sending.item.parent);
    upload.replaces = sending.item.document;
    upload.modified = sending.draft->modified;
    upload.cancel = job.active;
    upload.progress = [this, &job](qint64 sent) { progress(job, sent); };
    if (job.receiptRevision != sending.revision)
        job.receipt.reset();
    job.receiptRevision = sending.revision;
    upload.receipt = &job.receipt;
    bool committing = false;
    upload.confirm = [&](const QString &document, const QByteArray &signature) {
        return committing = m_library.beginCommit(sending, document, signature);
    };
    const auto item = m_drive.upload(upload);
    if (item) {
        std::lock_guard lock(m_mutex);
        job.info.item = item->id;
        job.draft = item->id;
    }
    if (committing)
        m_library.endCommit(sending, item);
    if (!item) {
        // The folder or the file has gone. The library finds a new place for
        // the draft when it looks again.
        if (item.error().code == Errc::NotFound)
            return fail(Errc::Server, item.error().message);
        return fail(item.error());
    }
    return {};
}

// ── Files from this computer ────────────────────────────────────────────

void Transfers::upload(const QStringList &files, const QString &folderId)
{
    for (const QString &file : files)
        m_planner.start([this, file, folderId] { planUpload(file, folderId); });
}

void Transfers::planUpload(const QString &file, const QString &folderId)
{
    const QFileInfo info(file);
    if (m_stopping || info.isSymLink())
        return;
    if (!info.isDir()) {
        add(Transfer::Upload, info.fileName(), info.size(),
            [this, file, folderId](Job &job) { return runUpload(job, file, folderId); });
        return;
    }

    auto folder = m_library.createFolder(folderId, info.fileName());
    if (!folder && folder.error().code == Errc::Exists) {
        if (auto siblings = m_library.children(folderId, Library::Known)) {
            for (const Entry &entry : std::as_const(*siblings)) {
                if (entry.name == info.fileName() && entry.item.isFolder())
                    folder = entry;
            }
        }
    }
    if (!folder) {
        add(Transfer::Upload, info.fileName(), 0,
            [error = folder.error()](Job &) -> Result<void> { return fail(error); });
        return;
    }
    const auto entries = QDir(file).entryInfoList(QDir::Files | QDir::Dirs | QDir::Hidden | QDir::NoDotAndDotDot);
    for (const QFileInfo &entry : entries) {
        if (!isScratchName(entry.fileName()))
            planUpload(entry.filePath(), folder->item.id);
    }
}

Result<void> Transfers::runUpload(Job &job, const QString &file, const QString &folderId)
{
    m_library.finishTrashing();
    UploadJob upload;
    upload.file = file;
    upload.name = nameToCloud(QFileInfo(file).fileName());
    upload.folder = folderFromId(folderId);
    upload.cancel = job.active;
    upload.progress = [this, &job](qint64 sent) { progress(job, sent); };
    upload.confirm = [&job](const QString &document, const QByteArray &) {
        job.attempt = document;
        return true;
    };
    upload.receipt = &job.receipt;
    std::optional<Item> arrived;
    if (!job.attempt.isEmpty()) {
        // The connection broke at the last moment. Better look than have two.
        const auto listing = m_drive.list(upload.folder);
        if (!listing)
            return fail(listing.error());
        const auto found = std::ranges::find(listing->items, job.attempt, &Item::document);
        if (found != listing->items.cend())
            arrived = *found;
    }
    const auto item = arrived ? Result<Item>(*arrived) : m_drive.upload(upload);
    if (!item)
        return fail(item.error());
    {
        std::lock_guard lock(m_mutex);
        job.info.item = item->id;
        job.info.name = nameFromCloud(item->name);
    }
    m_library.added(*item);
    return {};
}

// ── Files to this computer ──────────────────────────────────────────────

void Transfers::download(const QStringList &ids, const QString &directory)
{
    for (const QString &id : ids) {
        m_planner.start([this, id, directory] {
            if (const auto entry = m_library.entry(id))
                planDownload(*entry, directory);
        });
    }
}

void Transfers::planDownload(const Entry &entry, const QString &directory)
{
    if (m_stopping)
        return;
    if (entry.unsent()) {
        // Newer than what iCloud has.
        add(Transfer::Download, entry.name, entry.size(), [this, entry, directory](Job &job) {
            return copyDraft(job, entry.draft, entry.name, directory);
        });
        return;
    }
    if (!entry.item.isFolder()) {
        add(Transfer::Download, entry.name, entry.size(),
            [this, item = entry.item, directory](Job &job) { return runDownload(job, item, directory); });
        return;
    }
    QDir parent(directory);
    const QString name = freeName(parent, entry.name);
    // A copy with files missing is worse than a slow one.
    auto children = m_library.children(entry.item.id, Library::Current);
    if (!children || !parent.mkpath(name)) {
        const Error error = children ? Error{Errc::Io, qt_error_string()} : children.error();
        add(Transfer::Download, entry.name, 0, [error](Job &) -> Result<void> { return fail(error); });
        return;
    }
    for (const Entry &child : std::as_const(*children))
        planDownload(child, parent.filePath(name));
}

Result<void> Transfers::copyDraft(Job &job, const DraftPtr &draft, const QString &name, const QString &directory)
{
    const QDir target(directory);
    const QString path = target.filePath(freeName(target, name));
    if (!QFile::copy(draft->file, path))
        return fail(Errc::Io, qt_error_string());
    QFile::setPermissions(path, QFile::ReadOwner | QFile::WriteOwner | QFile::ReadGroup | QFile::ReadOther);
    std::lock_guard lock(m_mutex);
    job.info.file = path;
    return {};
}

Result<void> Transfers::runDownload(Job &job, const Item &item, const QString &directory)
{
    const QDir target(directory);
    const QString name = nameFromCloud(item.name);
    QFile file(target.filePath(u".%1.%2.part"_s.arg(name.left(60)).arg(job.info.id)));
    if (!file.open(QIODevice::ReadWrite))
        return fail(Errc::Io, file.errorString());

    if (item.size > 0) {
        const auto source = m_drive.download(item);
        if (!source)
            return fail(source.error());
        // What an interrupted attempt has brought stays good, except for
        // packages: Apple wraps them up anew each time.
        qint64 position = source->package ? 0 : std::min(file.size(), item.size);
        file.resize(position);
        file.seek(position);
        qint64 total = item.size;
        if (position < total) {
            HttpRequest request;
            request.url = source->url;
            request.timeout = {};
            request.cancel = job.active;
            if (position > 0)
                request.range = QByteArray::number(position) + '-';
            bool otherVersion = false;
            request.sink = [&](const HttpResponse &head, const char *data, qsizetype size) {
                total = head.totalSize();
                otherVersion = !source->package && (total != item.size || (position > 0 && head.status != 206));
                if (otherVersion || file.write(data, size) != size)
                    return false;
                position += size;
                progress(job, position);
                return true;
            };
            const auto response = m_http.perform(request);
            if (otherVersion) {
                file.remove();
                return fail(Errc::Changed, u"The file has changed in iCloud"_s);
            }
            if (!response) {
                if (response.error().code == Errc::Cancelled)
                    file.remove();
                return fail(response.error());
            }
            if (!response->ok())
                return fail(errorFromResponse(*response));
            if (total >= 0 && position != total)
                return fail(Errc::Network, u"The connection broke off"_s);
        }
    }
    file.setFileTime(QDateTime::fromSecsSinceEpoch(item.modified), QFileDevice::FileModificationTime);
    file.close();
    const QString path = target.filePath(freeName(target, name));
    if (!file.rename(path))
        return fail(Errc::Io, file.errorString());
    std::lock_guard lock(m_mutex);
    job.info.item = item.id;
    job.info.file = path;
    return {};
}

} // namespace icloud
