// SPDX-License-Identifier: GPL-3.0-or-later
#include "http.h"

#include <QFile>
#include <QLoggingCategory>
#include <QUrl>

#include <curl/curl.h>

#include <mutex>

namespace icloud {

Q_LOGGING_CATEGORY(lcHttp, "linuxicloud.http", QtInfoMsg)

namespace {

constexpr size_t kIdleHandles = 8;
constexpr long kConnectTimeout = 15;
// A transfer slower than this for this long is considered stuck.
constexpr long kStallBytesPerSecond = 64;

// Plain HTTP exists for the test server only.
const char *const kProtocols = qEnvironmentVariableIsSet("LINUXICLOUD_TEST_SERVER") ? "https,http" : "https";

struct Call {
    const HttpRequest *request;
    HttpResponse *response;
    CURL *curl;
    const std::atomic_bool *aborted;
    bool refused = false; // by the sink
};

size_t onHeader(char *data, size_t, size_t size, void *user)
{
    auto *call = static_cast<Call *>(user);
    const QByteArray line = QByteArray(data, qsizetype(size)).trimmed();
    if (line.startsWith("HTTP/")) {
        call->response->headers.clear(); // of the redirect before
    } else if (const auto colon = line.indexOf(':'); colon > 0) {
        call->response->headers.emplaceBack(line.first(colon).toLower(), line.sliced(colon + 1).trimmed());
    }
    return size;
}

size_t onBody(char *data, size_t, size_t size, void *user)
{
    auto *call = static_cast<Call *>(user);
    long status = 0;
    curl_easy_getinfo(call->curl, CURLINFO_RESPONSE_CODE, &status);
    if (call->request->sink && status >= 200 && status < 300) {
        call->response->status = int(status);
        if (call->request->sink(*call->response, data, qsizetype(size)))
            return size;
        call->refused = true;
        return CURL_WRITEFUNC_ERROR;
    }
    call->response->body.append(data, qsizetype(size));
    return size;
}

int onProgress(void *user, curl_off_t, curl_off_t, curl_off_t, curl_off_t sent)
{
    auto *call = static_cast<Call *>(user);
    if (*call->aborted || (call->request->cancel && call->request->cancel->cancelled()))
        return 1;
    if (call->request->sent)
        call->request->sent(sent);
    return 0;
}

} // namespace

struct HttpClient::Handle {
    explicit Handle(unsigned epoch) : curl(curl_easy_init()), epoch(epoch) { }
    ~Handle() { curl_easy_cleanup(curl); }
    CURL *curl;
    unsigned epoch;
};

struct HttpClient::ShareLocks {
    std::mutex mutexes[CURL_LOCK_DATA_LAST];
};

QByteArray HttpResponse::header(const QByteArray &name) const
{
    for (const auto &[key, value] : headers) {
        if (key == name)
            return value;
    }
    return {};
}

qint64 HttpResponse::totalSize() const
{
    if (const QByteArray range = header("content-range"); !range.isEmpty()) { // "bytes 0-9/1234"
        bool ok = false;
        const qint64 total = range.sliced(range.lastIndexOf('/') + 1).toLongLong(&ok);
        return ok ? total : -1;
    }
    const QByteArray length = header("content-length");
    return length.isEmpty() || !header("content-encoding").isEmpty() ? -1 : length.toLongLong();
}

HttpClient::HttpClient() : m_locks(std::make_unique<ShareLocks>())
{
    static std::once_flag once;
    std::call_once(once, [] { curl_global_init(CURL_GLOBAL_DEFAULT); });

    m_share = curl_share_init();
    curl_share_setopt(m_share, CURLSHOPT_USERDATA, m_locks.get());
    curl_share_setopt(m_share, CURLSHOPT_LOCKFUNC,
                      +[](CURL *, curl_lock_data data, curl_lock_access, void *user) {
                          static_cast<ShareLocks *>(user)->mutexes[data].lock();
                      });
    curl_share_setopt(m_share, CURLSHOPT_UNLOCKFUNC, +[](CURL *, curl_lock_data data, void *user) {
        static_cast<ShareLocks *>(user)->mutexes[data].unlock();
    });
    curl_share_setopt(m_share, CURLSHOPT_SHARE, CURL_LOCK_DATA_COOKIE);
    curl_share_setopt(m_share, CURLSHOPT_SHARE, CURL_LOCK_DATA_DNS);
    curl_share_setopt(m_share, CURLSHOPT_SHARE, CURL_LOCK_DATA_SSL_SESSION);
}

HttpClient::~HttpClient()
{
    m_idle.clear(); // the handles refer to the share
    curl_share_cleanup(m_share);
}

std::unique_ptr<HttpClient::Handle> HttpClient::borrow()
{
    const unsigned epoch = m_epoch;
    {
        QMutexLocker lock(&m_mutex);
        std::erase_if(m_idle, [epoch](const auto &handle) { return handle->epoch != epoch; });
        if (!m_idle.empty()) {
            auto handle = std::move(m_idle.back());
            m_idle.pop_back();
            return handle;
        }
    }
    return std::make_unique<Handle>(epoch);
}

void HttpClient::giveBack(std::unique_ptr<Handle> handle)
{
    // Keeps the connections, forgets the options.
    curl_easy_reset(handle->curl);
    QMutexLocker lock(&m_mutex);
    if (m_idle.size() < kIdleHandles)
        m_idle.push_back(std::move(handle));
}

Result<HttpResponse> HttpClient::perform(const HttpRequest &request)
{
    if (m_offline || m_aborted)
        return fail(Errc::Network, QStringLiteral("no network"));

    auto handle = borrow();
    CURL *curl = handle->curl;

    HttpResponse response;
    Call call{&request, &response, curl, &m_aborted};
    char errorText[CURL_ERROR_SIZE] = {};

    curl_easy_setopt(curl, CURLOPT_SHARE, m_share);
    curl_easy_setopt(curl, CURLOPT_COOKIEFILE, ""); // turns the cookie engine on
    curl_easy_setopt(curl, CURLOPT_NOSIGNAL, 1L);
    curl_easy_setopt(curl, CURLOPT_ERRORBUFFER, errorText);
    curl_easy_setopt(curl, CURLOPT_URL, request.url.constData());
    curl_easy_setopt(curl, CURLOPT_PROTOCOLS_STR, kProtocols);
    curl_easy_setopt(curl, CURLOPT_HTTP_VERSION, long(CURL_HTTP_VERSION_2TLS));
    curl_easy_setopt(curl, CURLOPT_TCP_KEEPALIVE, 1L);
    curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT, kConnectTimeout);
    curl_easy_setopt(curl, CURLOPT_TIMEOUT, long(request.timeout.count()));
    curl_easy_setopt(curl, CURLOPT_LOW_SPEED_LIMIT, kStallBytesPerSecond);
    curl_easy_setopt(curl, CURLOPT_LOW_SPEED_TIME, long(request.patience.count()));
    curl_easy_setopt(curl, CURLOPT_HEADERFUNCTION, onHeader);
    curl_easy_setopt(curl, CURLOPT_HEADERDATA, &call);
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, onBody);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, &call);
    curl_easy_setopt(curl, CURLOPT_NOPROGRESS, 0L);
    curl_easy_setopt(curl, CURLOPT_XFERINFOFUNCTION, onProgress);
    curl_easy_setopt(curl, CURLOPT_XFERINFODATA, &call);

    curl_slist *headers = nullptr;
    for (const QByteArray &line : request.headers)
        headers = curl_slist_append(headers, line.constData());
    // Apple's upload hosts never answer "100 Continue"; don't wait for it.
    headers = curl_slist_append(headers, "Expect:");
    curl_easy_setopt(curl, CURLOPT_HTTPHEADER, headers);

    curl_mime *mime = nullptr;
    if (request.upload) {
        mime = curl_mime_init(curl);
        curl_mimepart *part = curl_mime_addpart(mime);
        curl_mime_name(part, "files");
        curl_mime_filedata(part, QFile::encodeName(request.upload->path).constData());
        curl_mime_filename(part, request.upload->name.constData());
        curl_easy_setopt(curl, CURLOPT_MIMEPOST, mime);
    } else if (request.method != "GET") {
        curl_easy_setopt(curl, CURLOPT_POSTFIELDSIZE_LARGE, curl_off_t(request.body.size()));
        curl_easy_setopt(curl, CURLOPT_POSTFIELDS, request.body.constData());
        curl_easy_setopt(curl, CURLOPT_CUSTOMREQUEST, request.method.constData());
    }
    if (request.once)
        curl_easy_setopt(curl, CURLOPT_FRESH_CONNECT, 1L);
    if (request.range.isEmpty())
        curl_easy_setopt(curl, CURLOPT_ACCEPT_ENCODING, "");
    else
        curl_easy_setopt(curl, CURLOPT_RANGE, request.range.constData());

    const CURLcode code = curl_easy_perform(curl);
    long status = 0;
    curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &status);
    response.status = int(status);
    if (lcHttp().isDebugEnabled()) {
        curl_off_t total = 0;
        curl_off_t first = 0;
        long opened = 0;
        curl_easy_getinfo(curl, CURLINFO_TOTAL_TIME_T, &total);
        curl_easy_getinfo(curl, CURLINFO_STARTTRANSFER_TIME_T, &first);
        curl_easy_getinfo(curl, CURLINFO_NUM_CONNECTS, &opened);
        // Without the query: it holds the account's number.
        qCDebug(lcHttp).noquote() << request.method << QUrl(QString::fromUtf8(request.url)).path().left(60)
                                  << request.range << status << first / 1000 << "ms," << total / 1000
                                  << "ms in all," << (opened ? "new connection" : "reused");
    }

    curl_slist_free_all(headers);
    curl_mime_free(mime);
    giveBack(std::move(handle));

    switch (code) {
    case CURLE_OK:
        return response;
    case CURLE_ABORTED_BY_CALLBACK:
        if (m_aborted)
            return fail(Errc::Network, QStringLiteral("shutting down"));
        return fail(Errc::Cancelled, QStringLiteral("cancelled"));
    case CURLE_READ_ERROR:
    case CURLE_FILE_COULDNT_READ_FILE:
        return fail(Errc::Io, QStringLiteral("cannot read the file to send"));
    case CURLE_WRITE_ERROR:
        if (call.refused)
            return fail(Errc::Io, QStringLiteral("cannot store the received data"));
        [[fallthrough]];
    default:
        return fail(Errc::Network,
                    QString::fromUtf8(errorText[0] ? errorText : curl_easy_strerror(code)));
    }
}

void HttpClient::abort()
{
    {
        std::lock_guard lock(m_pauseMutex);
        m_aborted = true;
    }
    m_pause.notify_all();
}

bool HttpClient::pause(std::chrono::milliseconds time)
{
    std::unique_lock lock(m_pauseMutex);
    m_pause.wait_for(lock, time, [this] { return m_aborted.load(); });
    return !m_aborted;
}

QList<QByteArray> HttpClient::cookies() const
{
    QList<QByteArray> lines;
    CURL *curl = curl_easy_init();
    curl_easy_setopt(curl, CURLOPT_SHARE, m_share);
    curl_slist *list = nullptr;
    curl_easy_getinfo(curl, CURLINFO_COOKIELIST, &list);
    for (const curl_slist *entry = list; entry; entry = entry->next)
        lines.append(entry->data);
    curl_slist_free_all(list);
    curl_easy_cleanup(curl);
    return lines;
}

void HttpClient::setCookies(const QList<QByteArray> &lines)
{
    CURL *curl = curl_easy_init();
    curl_easy_setopt(curl, CURLOPT_SHARE, m_share);
    curl_easy_setopt(curl, CURLOPT_COOKIELIST, "ALL"); // erases them
    for (const QByteArray &line : lines)
        curl_easy_setopt(curl, CURLOPT_COOKIELIST, line.constData());
    curl_easy_cleanup(curl);
}

} // namespace icloud
