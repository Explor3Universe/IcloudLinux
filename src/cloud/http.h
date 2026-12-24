// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "multiplexer.h"
#include "result.h"

#include <QByteArray>
#include <QHash>
#include <QList>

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

    // The body leaves this computer at most once. libcurl repeats a request by
    // itself if a connection it had kept open turns out to be dead, even if the
    // server may have got it.
    bool once = false;
    // Goes out even while there seems to be no connection, to find out.
    bool probe = false;
    // How long after a loss to wait for the connection to come back. A change
    // of the network or a moment of sleep is not worth an error.
    std::chrono::seconds grace{15};
    CancelPtr cancel;
    // Limit for the whole request. 0 leaves only the stall detection, which
    // is what a transfer of unknown length needs.
    std::chrono::seconds timeout{30};
    // How long nothing at all may happen.
    std::chrono::seconds patience{25};
};

// Blocking HTTP for any number of threads. Small requests share one connection
// per server. The contents of files travel on connections of their own, so that
// neither is in the way of the other; those are kept in a pool. Cookies are
// common to all of them.
class HttpClient
{
public:
    HttpClient();
    ~HttpClient();
    HttpClient(const HttpClient &) = delete;
    HttpClient &operator=(const HttpClient &) = delete;

    // Asked for the proxy to use for a server ("https://host"), "" for none.
    // May block.
    std::function<QByteArray(const QByteArray &server)> proxyFor;
    // Something did not get through, although there seemed to be a connection.
    std::function<void()> onTrouble;
    // Someone could use the connection that is missing.
    std::function<void()> onMissed;

    Result<HttpResponse> perform(const HttpRequest &request);

    // Netscape cookie file lines, the format libcurl reads and writes.
    QList<QByteArray> cookies() const;
    void setCookies(const QList<QByteArray> &lines);

    // Connections opened before a change of the network may be dead, but only
    // a timeout would tell. Opens new ones from here on. What is under way
    // fails right now if the judge says so.
    void renewConnections(StillGood judge = {});
    // While it is known that there is no connection, requests wait for their
    // grace to be over and then fail, instead of each running into a timeout.
    void setOffline(bool offline);
    // Starts the grace over.
    void excuseOffline();
    // Waits for the small requests under way.
    void drain(std::chrono::milliseconds patience);

    // For good: whatever is under way fails, and so does everything after it.
    void abort();
    // Waits before the next attempt. False if there is no point in one.
    bool pause(std::chrono::milliseconds time);
    // Waits for the connection, at most for the rest of the grace.
    bool awaitConnection(std::chrono::seconds grace, const CancelPtr &cancel = {});

private:
    using Clock = std::chrono::steady_clock;
    struct Handle;
    struct Share;

    std::unique_ptr<Handle> borrow();
    void giveBack(std::unique_ptr<Handle> handle);
    QByteArray proxy(const QByteArray &url);

    std::unique_ptr<Share> m_share;
    std::unique_ptr<Multiplexer> m_calls;
    std::atomic_uint m_epoch = 0; // of the connections

    std::mutex m_stateMutex;
    std::condition_variable m_stateChanged;
    std::atomic_bool m_aborted = false;
    bool m_offline = false;
    Clock::time_point m_offlineSince;
    int m_underWay = 0; // small requests

    mutable std::mutex m_mutex;
    std::vector<std::unique_ptr<Handle>> m_idle;
    std::shared_ptr<const StillGood> m_judge;
    struct Proxy {
        QByteArray address;
        Clock::time_point until;
    };
    QHash<QByteArray, Proxy> m_proxies; // by scheme and host
};

} // namespace icloud
