// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "result.h"

#include <QByteArray>
#include <QList>
#include <QMutex>

#include <atomic>
#include <chrono>
#include <condition_variable>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <vector>



namespace icloud {

// Shared between whoever waits for a request and whoever may give up on it.
class CancelToken
{
public:
    void cancel() { m_cancelled = true; }
    bool cancelled() const { return m_cancelled; }

private:
    std::atomic_bool m_cancelled = false;
};
using CancelPtr = std::shared_ptr<CancelToken>;

struct HttpResponse {
    int status = 0;
    QByteArray body;
    QList<std::pair<QByteArray, QByteArray>> headers; // names in lower case

    QByteArray header(const QByteArray &name) const;
    bool ok() const { return status >= 200 && status < 300; }
    // Size of the whole thing, also if this is only a part of it; -1 if the
    // server does not say.
    qint64 totalSize() const;
};

struct HttpRequest {
    QByteArray method = "GET";
    QByteArray url;
    QList<QByteArray> headers; // "Name: value"
    QByteArray body;

    // Sends this file as multipart/form-data instead of the body, straight
    // from the disk.
    struct Upload {
        QString path;
        QByteArray name;
    };
    std::optional<Upload> upload;

    QByteArray range; // "first-last"

    // Receives the body of a 2xx answer as it arrives; false aborts. Without
    // it the body ends up in HttpResponse::body.
    std::function<bool(const HttpResponse &head, const char *data, qsizetype size)> sink;
    std::function<void(qint64 sent)> sent;

    // Sent at most once. libcurl repeats a request by itself if a connection
    // it had kept open turns out to be dead, even if the server got it.
    bool once = false;
    CancelPtr cancel;
    // Limit for the whole request. 0 leaves only the stall detection, which
    // is what a transfer of unknown length needs.
    std::chrono::seconds timeout{30};
    // How long nothing at all may happen.
    std::chrono::seconds patience{25};
};

// Blocking HTTP on a pool of libcurl handles. Any number of threads may use it
// at once: every request borrows a handle, and with it a connection that is
// still open from an earlier request. Cookies are common to all of them.
class HttpClient
{
public:
    HttpClient();
    ~HttpClient();
    HttpClient(const HttpClient &) = delete;
    HttpClient &operator=(const HttpClient &) = delete;

    Result<HttpResponse> perform(const HttpRequest &request);

    // Netscape cookie file lines, the format libcurl reads and writes.
    QList<QByteArray> cookies() const;
    void setCookies(const QList<QByteArray> &lines);

    // Connections opened before a suspend or a network change are dead, but
    // only a timeout would tell. Forget them right away.
    void dropConnections() { ++m_epoch; }
    // While the computer knows it has no network, requests fail at once
    // instead of running into timeouts.
    void setOffline(bool offline) { m_offline = offline; }

    // For good: whatever is under way fails, and so does everything after it.
    void abort();
    // Waits before the next attempt. False if there is no point in one.
    bool pause(std::chrono::milliseconds time);

private:
    struct Handle;
    class Lease;

    std::unique_ptr<Handle> borrow();
    void giveBack(std::unique_ptr<Handle> handle);

    void *m_share = nullptr;
    struct ShareLocks;
    std::unique_ptr<ShareLocks> m_locks;
    std::atomic_uint m_epoch = 0;
    std::atomic_bool m_offline = false;
    std::atomic_bool m_aborted = false;
    std::mutex m_pauseMutex;
    std::condition_variable m_pause;
    QMutex m_mutex;
    std::vector<std::unique_ptr<Handle>> m_idle;
};

} // namespace icloud
