// SPDX-License-Identifier: GPL-3.0-or-later
#include "http.h"

#include <QFile>
#include <QLoggingCategory>
#include <QUrl>

#include <curl/curl.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <sys/socket.h>

#include <algorithm>

namespace icloud {

Q_LOGGING_CATEGORY(lcHttp, "linuxicloud.http", QtInfoMsg)

using namespace std::chrono_literals;

namespace {

constexpr size_t kIdleHandles = 8;
constexpr long kConnectTimeout = 10;
// A transfer slower than this for as long as its patience is considered stuck.
constexpr long kStallBytesPerSecond = 64;
// How long the other side may leave us without a sign of life, on the level of
// packets. Far shorter than the patience with a server that is thinking. A long
// upload would have to start over, so it gets a little more.
constexpr int kSilence = 12'000;
constexpr int kSilenceOfTransfer = 45'000;
constexpr long kKeepAliveAfter = 10;
constexpr long kKeepAliveEvery = 5;
constexpr long kIdleSeconds = 120;
constexpr auto kProxyLifetime = 1min;

// Plain HTTP exists for the test server only.
const char *const kProtocols = qEnvironmentVariableIsSet("LINUXICLOUD_TEST_SERVER") ? "https,http" : "https";

struct Call {
    const HttpRequest *request;
    HttpResponse *response;
    CURL *curl;
    const std::atomic_bool *aborted;
    std::function<bool()> lost;
    qsizetype position = 0; // in the body
    bool bodyTouched = false; // a part of it may have reached the server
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
    if (*call->aborted || (call->request->cancel && call->request->cancel->cancelled()) || call->lost())
        return 1;
    if (call->request->sent)
        call->request->sent(sent);
    return 0;
}

size_t onSend(char *buffer, size_t, size_t room, void *user)
{
    auto *call = static_cast<Call *>(user);
    const QByteArray &body = call->request->body;
    const auto size = std::min(qsizetype(room), body.size() - call->position);
    std::copy_n(body.constData() + call->position, size, buffer);
    call->position += size;
    call->bodyTouched = true;
    return size_t(size);
}

// libcurl wants to send the body once more.
int onRewind(void *user, curl_off_t offset, int)
{
    auto *call = static_cast<Call *>(user);
    if (call->request->once && call->bodyTouched)
        return CURL_SEEKFUNC_FAIL;
    call->position = offset;
    return CURL_SEEKFUNC_OK;
}

int onSocket(void *user, curl_socket_t socket, curlsocktype)
{
    const int silence = *static_cast<const int *>(user);
    ::setsockopt(socket, IPPROTO_TCP, TCP_USER_TIMEOUT, &silence, sizeof silence);
    return CURL_SOCKOPT_OK;
}

} // namespace

struct HttpClient::Handle {
    explicit Handle(unsigned epoch) : curl(curl_easy_init()), epoch(epoch) { }
    ~Handle() { curl_easy_cleanup(curl); }
    CURL *curl;
    unsigned epoch;
};

// What all handles have in common. Not the addresses of the servers: the system
// remembers them, and knows when the network has become another one.
struct HttpClient::Share {
    Share()
    {
        static std::once_flag once;
        std::call_once(once, [] { curl_global_init(CURL_GLOBAL_DEFAULT); });
        handle = curl_share_init();
        curl_share_setopt(handle, CURLSHOPT_USERDATA, this);
        curl_share_setopt(handle, CURLSHOPT_LOCKFUNC,
                          +[](CURL *, curl_lock_data data, curl_lock_access, void *user) {
                              static_cast<Share *>(user)->mutexes[data].lock();
                          });
        curl_share_setopt(handle, CURLSHOPT_UNLOCKFUNC, +[](CURL *, curl_lock_data data, void *user) {
            static_cast<Share *>(user)->mutexes[data].unlock();
        });
        curl_share_setopt(handle, CURLSHOPT_SHARE, CURL_LOCK_DATA_COOKIE);
        curl_share_setopt(handle, CURLSHOPT_SHARE, CURL_LOCK_DATA_SSL_SESSION);
    }
    ~Share() { curl_share_cleanup(handle); }

    CURLSH *handle;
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

HttpClient::HttpClient()
    : m_share(std::make_unique<Share>())
    , m_calls(std::make_unique<Multiplexer>([this] {
        std::lock_guard lock(m_mutex);
        m_idle.clear();
    }))
{
}

HttpClient::~HttpClient()
{
    m_calls.reset(); // its thread uses the rest
}

std::unique_ptr<HttpClient::Handle> HttpClient::borrow()
{
    const unsigned epoch = m_epoch;
    {
        std::lock_guard lock(m_mutex);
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
    std::lock_guard lock(m_mutex);
    if (m_idle.size() < kIdleHandles && handle->epoch == m_epoch)
        m_idle.push_back(std::move(handle));
}

QByteArray HttpClient::proxy(const QByteArray &url)
{
    if (!proxyFor)
        return {};
    const auto path = url.indexOf('/', 8); // after "https://"
    const QByteArray server = path < 0 ? url : url.first(path);
    {
        std::lock_guard lock(m_mutex);
        if (const auto known = m_proxies.constFind(server); known != m_proxies.cend() && Clock::now() < known->until)
            return known->address;
    }
    const QByteArray address = proxyFor(server);
    std::lock_guard lock(m_mutex);
    m_proxies.insert(server, {address, Clock::now() + kProxyLifetime});
    return address;
}

Result<HttpResponse> HttpClient::perform(const HttpRequest &request)
{
    if (!request.probe && !awaitConnection(request.grace, request.cancel)) {
        if (request.cancel && request.cancel->cancelled())
            return fail(Errc::Cancelled, QStringLiteral("cancelled"));
        return fail(Error{.code = Errc::Network, .message = QStringLiteral("no connection"), .rejected = true});
    }

    const bool transfer = request.sink || request.upload || !request.range.isEmpty();
    auto handle = transfer ? borrow() : std::make_unique<Handle>(m_epoch);
    CURL *curl = handle->curl;

    HttpResponse response;
    Call call{.request = &request, .response = &response, .curl = curl, .aborted = &m_aborted, .lost = {}};
    // Asks at most once after every change of the network.
    call.lost = [this, curl, seen = handle->epoch, good = true]() mutable {
        if (const unsigned epoch = m_epoch; epoch != seen) {
            seen = epoch;
            std::unique_lock lock(m_mutex);
            const auto judge = m_judge;
            lock.unlock();
            const char *address = nullptr;
            curl_easy_getinfo(curl, CURLINFO_LOCAL_IP, &address);
            good = good && (!judge || !*judge || (*judge)(address));
        }
        return !good;
    };
    char errorText[CURL_ERROR_SIZE] = {};

    curl_easy_setopt(curl, CURLOPT_SHARE, m_share->handle);
    curl_easy_setopt(curl, CURLOPT_COOKIEFILE, ""); // turns the cookie engine on
    curl_easy_setopt(curl, CURLOPT_NOSIGNAL, 1L);
    curl_easy_setopt(curl, CURLOPT_ERRORBUFFER, errorText);
    curl_easy_setopt(curl, CURLOPT_URL, request.url.constData());
    curl_easy_setopt(curl, CURLOPT_PROTOCOLS_STR, kProtocols);
    curl_easy_setopt(curl, CURLOPT_PROXY, proxy(request.url).constData());
    curl_easy_setopt(curl, CURLOPT_TCP_KEEPALIVE, 1L);
    curl_easy_setopt(curl, CURLOPT_TCP_KEEPIDLE, kKeepAliveAfter);
    curl_easy_setopt(curl, CURLOPT_TCP_KEEPINTVL, kKeepAliveEvery);
    curl_easy_setopt(curl, CURLOPT_SOCKOPTFUNCTION, onSocket);
    curl_easy_setopt(curl, CURLOPT_SOCKOPTDATA, transfer ? &kSilenceOfTransfer : &kSilence);
    curl_easy_setopt(curl, CURLOPT_MAXAGE_CONN, kIdleSeconds);
    curl_easy_setopt(curl, CURLOPT_CONNECTTIMEOUT, kConnectTimeout);
    curl_easy_setopt(curl, CURLOPT_TIMEOUT, long(request.timeout.count()));
    curl_easy_setopt(curl, CURLOPT_LOW_SPEED_LIMIT, kStallBytesPerSecond);
    curl_easy_setopt(curl, CURLOPT_LOW_SPEED_TIME, long(request.patience.count()));
    curl_easy_setopt(curl, CURLOPT_HEADERFUNCTION, onHeader);
    curl_easy_setopt(curl, CURLOPT_HEADERDATA, &call);
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, onBody);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, &call);
    if (transfer) {
        // One connection each anyway, and HTTP/2 would only add its own window
        // to that of TCP.
        curl_easy_setopt(curl, CURLOPT_HTTP_VERSION, long(CURL_HTTP_VERSION_1_1));
        curl_easy_setopt(curl, CURLOPT_NOPROGRESS, 0L);
        curl_easy_setopt(curl, CURLOPT_XFERINFOFUNCTION, onProgress);
        curl_easy_setopt(curl, CURLOPT_XFERINFODATA, &call);
    } else {
        curl_easy_setopt(curl, CURLOPT_HTTP_VERSION, long(CURL_HTTP_VERSION_2TLS));
        curl_easy_setopt(curl, CURLOPT_PIPEWAIT, 1L); // rather than a second connection
    }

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
        curl_easy_setopt(curl, CURLOPT_POST, 1L);
        curl_easy_setopt(curl, CURLOPT_POSTFIELDSIZE_LARGE, curl_off_t(request.body.size()));
        curl_easy_setopt(curl, CURLOPT_READFUNCTION, onSend);
        curl_easy_setopt(curl, CURLOPT_READDATA, &call);
        curl_easy_setopt(curl, CURLOPT_SEEKFUNCTION, onRewind);
        curl_easy_setopt(curl, CURLOPT_SEEKDATA, &call);
        curl_easy_setopt(curl, CURLOPT_CUSTOMREQUEST, request.method.constData());
    }
    if (request.range.isEmpty())
        curl_easy_setopt(curl, CURLOPT_ACCEPT_ENCODING, "");
    else
        curl_easy_setopt(curl, CURLOPT_RANGE, request.range.constData());

    CURLcode code = CURLE_OK;
    if (transfer) {
        code = curl_easy_perform(curl);
    } else {
        {
            std::lock_guard lock(m_stateMutex);
            ++m_underWay;
        }
        code = CURLcode(m_calls->run(curl, request.cancel.get()));
        {
            std::lock_guard lock(m_stateMutex);
            --m_underWay;
        }
        m_stateChanged.notify_all();
    }

    long status = 0;
    curl_easy_getinfo(curl, CURLINFO_RESPONSE_CODE, &status);
    response.status = int(status);
    if (lcHttp().isDebugEnabled()) {
        curl_off_t total = 0;
        curl_off_t first = 0;
        curl_off_t sent = 0;
        long opened = 0;
        long version = 0;
        curl_easy_getinfo(curl, CURLINFO_TOTAL_TIME_T, &total);
        curl_easy_getinfo(curl, CURLINFO_STARTTRANSFER_TIME_T, &first);
        curl_easy_getinfo(curl, CURLINFO_POSTTRANSFER_TIME_T, &sent);
        curl_easy_getinfo(curl, CURLINFO_NUM_CONNECTS, &opened);
        curl_easy_getinfo(curl, CURLINFO_HTTP_VERSION, &version);
        // Without the query: it holds the account's number.
        qCDebug(lcHttp).noquote() << request.method << QUrl(QString::fromUtf8(request.url)).path().left(60)
                                  << request.range << status << "sent after" << sent / 1000 << "ms, answer after"
                                  << first / 1000 << "ms," << total / 1000 << "ms in all," << (version == CURL_HTTP_VERSION_2_0 ? "HTTP/2," : "HTTP/1,") << (opened ? "new connection" : "reused")
                                  << (code == CURLE_OK ? "" : curl_easy_strerror(code));
    }
    const bool lost = code == CURLE_ABORTED_BY_CALLBACK && call.lost();

    curl_slist_free_all(headers);
    curl_mime_free(mime);
    if (transfer)
        giveBack(std::move(handle));

    switch (code) {
    case CURLE_OK:
        return response;
    case CURLE_ABORTED_BY_CALLBACK:
        if (m_aborted)
            return fail(Errc::Network, QStringLiteral("shutting down"));
        if (request.cancel && request.cancel->cancelled())
            return fail(Errc::Cancelled, QStringLiteral("cancelled"));
        if (lost)
            return fail(Errc::Network, QStringLiteral("the network has changed"));
        return fail(Errc::Cancelled, QStringLiteral("cancelled"));
    case CURLE_READ_ERROR:
    case CURLE_FILE_COULDNT_READ_FILE:
        return fail(Errc::Io, QStringLiteral("cannot read the file to send"));
    case CURLE_WRITE_ERROR:
        if (call.refused)
            return fail(Errc::Io, QStringLiteral("cannot store the received data"));
        [[fallthrough]];
    default:
        if (onTrouble)
            onTrouble();
        return fail(Error{.code = Errc::Network,
                          .message = QString::fromUtf8(errorText[0] ? errorText : curl_easy_strerror(code)),
                          .rejected = !request.upload && !call.bodyTouched});
    }
}

// ── The connection as a whole ───────────────────────────────────────────

void HttpClient::renewConnections(StillGood judge)
{
    {
        std::lock_guard lock(m_mutex);
        m_judge = std::make_shared<const StillGood>(judge);
        m_proxies.clear();
        m_idle.clear();
        ++m_epoch;
    }
    m_calls->renew(std::move(judge));
}

void HttpClient::setOffline(bool offline)
{
    {
        std::lock_guard lock(m_stateMutex);
        if (offline && !m_offline)
            m_offlineSince = Clock::now();
        m_offline = offline;
    }
    m_stateChanged.notify_all();
}

void HttpClient::excuseOffline()
{
    std::lock_guard lock(m_stateMutex);
    m_offlineSince = Clock::now();
}

void HttpClient::drain(std::chrono::milliseconds patience)
{
    std::unique_lock lock(m_stateMutex);
    m_stateChanged.wait_for(lock, patience, [this] { return m_underWay == 0 || m_aborted; });
}

bool HttpClient::awaitConnection(std::chrono::seconds grace, const CancelPtr &cancel)
{
    std::unique_lock lock(m_stateMutex);
    if (!m_offline)
        return !m_aborted;
    lock.unlock();
    if (onMissed)
        onMissed();
    lock.lock();
    while (m_offline && !m_aborted && !(cancel && cancel->cancelled())) {
        const auto left = m_offlineSince + grace - Clock::now();
        if (left <= 0s)
            return false;
        // Nobody wakes us up for a cancelled request.
        m_stateChanged.wait_for(lock, cancel ? std::min<Clock::duration>(left, 100ms) : left);
    }
    return !m_offline && !m_aborted && !(cancel && cancel->cancelled());
}

void HttpClient::abort()
{
    {
        std::lock_guard lock(m_stateMutex);
        m_aborted = true;
    }
    m_stateChanged.notify_all();
    m_calls->stop();
}

bool HttpClient::pause(std::chrono::milliseconds time)
{
    std::unique_lock lock(m_stateMutex);
    return !m_stateChanged.wait_for(lock, time, [this] { return m_aborted.load(); });
}

QList<QByteArray> HttpClient::cookies() const
{
    QList<QByteArray> lines;
    CURL *curl = curl_easy_init();
    curl_easy_setopt(curl, CURLOPT_SHARE, m_share->handle);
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
    curl_easy_setopt(curl, CURLOPT_SHARE, m_share->handle);
    curl_easy_setopt(curl, CURLOPT_COOKIELIST, "ALL"); // erases them
    for (const QByteArray &line : lines)
        curl_easy_setopt(curl, CURLOPT_COOKIELIST, line.constData());
    curl_easy_cleanup(curl);
}

} // namespace icloud
