// SPDX-License-Identifier: GPL-3.0-or-later
#include "session.h"

#include <QJsonArray>
#include <QJsonDocument>
#include <QLoggingCategory>
#include <QRandomGenerator>
#include <QUrl>
#include <QUuid>

#include <algorithm>

using namespace Qt::StringLiterals;

namespace icloud {

Q_LOGGING_CATEGORY(lcSession, "linuxicloud.session", QtInfoMsg)

namespace {

// The web client this one passes for. The session was opened in a browser, so
// it goes on as one.
constexpr auto kUserAgent = "User-Agent: Mozilla/5.0 (Macintosh; Intel Mac OS X 10_15_7) "
                            "AppleWebKit/605.1.15 (KHTML, like Gecko) Version/18.3.1 Safari/605.1.15";
constexpr auto kBuildNumber = "2534Project66"_L1;
constexpr auto kMasteringNumber = "2534B22"_L1;

constexpr int kAttempts = 3;
constexpr int kAttemptsWhenBusy = 6;
// Someone is waiting. After this long the bad news is better than another try.
constexpr auto kPatience = std::chrono::seconds(30);
constexpr int kLongestPause = 8; // seconds, if the server names one
// Before believing that the session has ended, ask once more after a moment.
constexpr auto kSecondThoughts = std::chrono::seconds(3);

QString setupUrl(const QString &domain, const QString &path)
{
    static const QString testServer = qEnvironmentVariable("LINUXICLOUD_TEST_SERVER");
    const QString base = testServer.isEmpty() ? u"https://setup."_s + domain : testServer;
    return base + u"/setup/ws/1/"_s + path;
}

bool isExpired(int status)
{
    return status == 401 || status == 421 || status == 450;
}

// Or else from something in between: a proxy, a filter, the login page of a
// hotel. What that says about the session or a file means nothing.
bool isFromApple(const HttpResponse &response)
{
    return response.header("server").startsWith("AppleHttpServer")
        || !QJsonDocument::fromJson(response.body).isNull();
}

QByteArray toJson(const QJsonValue &value)
{
    if (value.isUndefined() || value.isNull())
        return "null";
    return value.isArray() ? QJsonDocument(value.toArray()).toJson(QJsonDocument::Compact)
                           : QJsonDocument(value.toObject()).toJson(QJsonDocument::Compact);
}

} // namespace

Error errorFromResponse(const HttpResponse &response)
{
    const QJsonObject json = QJsonDocument::fromJson(response.body).object();
    QString code = json["serverErrorCode"_L1].toString();
    if (code.isEmpty())
        code = json["error_code"_L1].toVariant().toString();
    QString reason = json["reason"_L1].toString();
    if (reason.isEmpty())
        reason = json["error"_L1].toVariant().toString();

    const QString message = u"HTTP %1 %2 %3"_s.arg(response.status).arg(code, reason).simplified();
    const int retryAfter = std::max(0, response.header("retry-after").toInt()); // or a date: 0
    if (!isFromApple(response))
        return {.code = Errc::Server, .message = message, .retryAfter = retryAfter};
    if (isExpired(response.status))
        return {Errc::SignedOut, message};
    if (code.contains("QUOTA"_L1) || response.status == 507 || response.status == 413)
        return {Errc::Quota, message};
    if (code == "UNIQUE_FIELD_FAILURE"_L1)
        return {Errc::Exists, message};
    if (code == "NOT_FOUND"_L1 || response.status == 404 || response.status == 410)
        return {Errc::NotFound, message};
    // Every change locks the whole drive for a moment, for all devices alike.
    if (code == "ZONE_BUSY"_L1 || code == "TRY_AGAIN_LATER"_L1 || response.status == 429)
        return {.code = Errc::Server, .message = message, .rejected = true, .retryAfter = retryAfter};
    if (response.status >= 500)
        return {.code = Errc::Server, .message = message, .retryAfter = retryAfter};
    return {Errc::Refused, message};
}

Session::Session(HttpClient &http) : m_http(http) { }

Session::State Session::state() const
{
    std::lock_guard lock(m_mutex);
    return m_state;
}

bool Session::signedIn() const
{
    std::lock_guard lock(m_mutex);
    return !m_state.sessionToken.isEmpty();
}

Account Session::account() const
{
    std::lock_guard lock(m_mutex);
    return m_state.account;
}

QString Session::accountId() const
{
    std::lock_guard lock(m_mutex);
    return m_state.dsid;
}

bool Session::restore(const QJsonObject &saved)
{
    State state;
    state.sessionToken = saved["sessionToken"_L1].toString();
    state.trustToken = saved["trustToken"_L1].toString();
    state.country = saved["country"_L1].toString();
    state.domain = saved["domain"_L1].toString(u"icloud.com"_s);
    state.clientId = saved["clientId"_L1].toString();
    state.dsid = saved["dsid"_L1].toString();
    state.account = {saved["name"_L1].toString(), saved["email"_L1].toString()};
    if (state.sessionToken.isEmpty())
        return false;

    QList<QByteArray> cookies;
    for (const QJsonValue line : saved["cookies"_L1].toArray())
        cookies.append(line.toString().toUtf8());
    m_http.setCookies(cookies);

    std::lock_guard lock(m_mutex);
    m_state = std::move(state);
    return true;
}

QJsonObject Session::save() const
{
    const State state = this->state();
    QJsonArray cookies;
    for (const QByteArray &line : m_http.cookies())
        cookies.append(QString::fromUtf8(line));
    return {
        {"sessionToken"_L1, state.sessionToken},
        {"trustToken"_L1, state.trustToken},
        {"country"_L1, state.country},
        {"domain"_L1, state.domain},
        {"clientId"_L1, state.clientId},
        {"dsid"_L1, state.dsid},
        {"name"_L1, state.account.name},
        {"email"_L1, state.account.email},
        {"cookies"_L1, cookies},
    };
}

Result<void> Session::signIn(const BrowserLogin &browser)
{
    {
        std::lock_guard renewing(m_renewing);
        m_http.setCookies(browser.cookies);
        {
            std::lock_guard lock(m_mutex);
            m_state = {};
            m_state.sessionToken = browser.sessionToken;
            m_state.trustToken = browser.trustToken;
            m_state.country = browser.country;
            m_state.domain = browser.domain.isEmpty() ? u"icloud.com"_s : browser.domain;
            m_state.clientId = QUuid::createUuid().toString(QUuid::WithoutBraces);
        }
        m_disapproved = false;
        // Our own login rather than the browser's cookies: it asks for the long
        // session no matter what was ticked on the page.
        if (auto done = login(); !done) {
            if (done.error().transient())
                return done;
            if (auto valid = validate(); !valid)
                return valid;
        }
        ++m_generation;
    }
    if (onChanged)
        onChanged();
    return {};
}

void Session::signOut()
{
    const State state = this->state();
    if (state.valid) {
        // Best effort: the cookies are forgotten here either way.
        const QJsonObject body{{"trustBrowser"_L1, false}, {"allBrowsers"_L1, false}};
        HttpRequest request = prepare(setupUrl(state.domain, u"logout"_s),
                                      {{u"dsid"_s, state.dsid}}, body);
        request.timeout = std::chrono::seconds(8);
        (void)m_http.perform(request);
    }
    m_http.setCookies({});
    std::lock_guard lock(m_mutex);
    m_state = {};
}

HttpRequest Session::prepare(const QString &url, const QList<std::pair<QString, QString>> &query,
                             const QJsonValue &body) const
{
    const State state = this->state();
    QByteArray full = url.toUtf8() + "?clientBuildNumber=" + QByteArray(kBuildNumber.data())
        + "&clientMasteringNumber=" + QByteArray(kMasteringNumber.data()) + "&clientId="
        + state.clientId.toUtf8();
    for (const auto &[key, value] : query)
        full += '&' + key.toUtf8() + '=' + QUrl::toPercentEncoding(value);

    HttpRequest request;
    request.method = "POST";
    request.url = full;
    request.body = toJson(body);
    const QByteArray home = "https://www." + state.domain.toUtf8();
    request.headers = {kUserAgent, "Origin: " + home, "Referer: " + home + "/",
                       "Content-Type: application/json", "Accept: application/json"};
    return request;
}

Result<QJsonObject> Session::setup(const QString &path, const QJsonValue &body)
{
    const State state = this->state();
    QList<std::pair<QString, QString>> query;
    if (!state.dsid.isEmpty())
        query.append({u"dsid"_s, state.dsid});
    HttpRequest request = prepare(setupUrl(state.domain, path), query, body);
    request.probe = true;
    auto response = m_http.perform(request);
    if (!response)
        return fail(response.error());
    if (!response->ok() || !isFromApple(*response))
        return fail(errorFromResponse(*response));
    return QJsonDocument::fromJson(response->body).object();
}

Result<void> Session::validate()
{
    auto answer = setup(u"validate"_s, QJsonValue::Null);
    if (!answer)
        return fail(answer.error());
    if (!(*answer)["webservices"_L1].isObject())
        return fail(Errc::SignedOut, u"Apple did not accept the saved cookies"_s);
    return adopt(*answer);
}

Result<void> Session::login()
{
    for (int attempt = 0; attempt < 2; ++attempt) {
        const State state = this->state();
        if (state.sessionToken.isEmpty())
            return fail(Errc::SignedOut, u"not signed in"_s);
        const QJsonObject body{
            {"accountCountryCode"_L1, state.country},
            {"dsWebAuthToken"_L1, state.sessionToken},
            {"extended_login"_L1, true},
            {"trustToken"_L1, state.trustToken},
        };
        HttpRequest request = prepare(setupUrl(state.domain, u"accountLogin"_s), {}, body);
        request.probe = true;
        auto response = m_http.perform(request);
        if (!response)
            return fail(response.error());

        const QJsonObject answer = QJsonDocument::fromJson(response->body).object();
        // Accounts of mainland China live on servers of their own.
        const QString domain = answer["domainToUse"_L1].toString().toLower();
        if (!domain.isEmpty() && domain != state.domain
            && (domain == "icloud.com"_L1 || domain == "icloud.com.cn"_L1)) {
            std::lock_guard lock(m_mutex);
            m_state.domain = domain;
            continue;
        }
        if (!response->ok() || !isFromApple(*response))
            return fail(errorFromResponse(*response));
        if (answer["hsaChallengeRequired"_L1].toBool() || !answer["webservices"_L1].isObject())
            return fail(Errc::SignedOut, u"Apple asks for a verification code again"_s);
        return adopt(answer);
    }
    return fail(Errc::Protocol, u"Apple keeps redirecting the login"_s);
}

Result<void> Session::adopt(const QJsonObject &answer)
{
    const QJsonObject info = answer["dsInfo"_L1].toObject();
    const QJsonObject services = answer["webservices"_L1].toObject();
    const auto url = [&services](QLatin1StringView key) { return services[key]["url"_L1].toString(); };

    std::lock_guard lock(m_mutex);
    m_state.dsid = info["dsid"_L1].toVariant().toString();
    m_state.account.name = info["fullName"_L1].toString();
    m_state.account.email = info["appleId"_L1].toString();
    if (m_state.account.email.isEmpty())
        m_state.account.email = info["primaryEmail"_L1].toString();
    m_state.endpoints = {
        {Endpoint::Drive, url("drivews"_L1)},
        {Endpoint::Documents, url("docws"_L1)},
        {Endpoint::Account, url("account"_L1)},
    };
    m_state.approvalRequired = services["drivews"_L1]["pcsRequired"_L1].toBool();
    m_state.valid = !m_state.endpoints[Endpoint::Drive].isEmpty()
        && !m_state.endpoints[Endpoint::Documents].isEmpty();
    if (!m_state.valid)
        return fail(Errc::Refused, answer["termsUpdateNeeded"_L1].toBool()
                        ? u"Apple has new terms to agree to"_s
                        : u"This account has no iCloud Drive"_s);
    return {};
}

Result<void> Session::ensure()
{
    if (state().valid)
        return {};
    return renew(m_generation);
}

Result<void> Session::check()
{
    const unsigned generation = m_generation;
    if (state().valid) {
        std::unique_lock renewing(m_renewing, std::try_to_lock);
        if (!renewing) // someone is asking already
            return ensure();
        // This also tells if the account has moved to other servers, and Apple
        // likes to hand out new cookies along with it.
        const auto before = m_http.cookies();
        const auto valid = validate();
        if (valid && m_http.cookies() != before && onChanged)
            onChanged();
        if (valid || valid.error().transient())
            return valid;
    }
    return renew(generation, true);
}

// The cookies are the quick way in, the token the thorough one.
Result<void> Session::authenticate(bool withCookies)
{
    Result<void> done = withCookies ? validate() : login();
    if (!done && !done.error().transient())
        done = withCookies ? login() : validate();
    return done;
}

Result<void> Session::renew(unsigned seenGeneration, bool insist)
{
    const auto unapproved = [this, insist] { return m_approving || (m_disapproved && !insist); };
    const Error waiting{.code = Errc::Server, .message = u"No device has approved the access yet"_s,
                        .rejected = true};
    if (unapproved())
        return fail(waiting);
    std::lock_guard renewing(m_renewing);
    if (m_generation != seenGeneration)
        return {}; // someone else just did
    if (unapproved())
        return fail(waiting);

    if (!signedIn())
        return fail(Errc::SignedOut, u"not signed in"_s);

    // Cookies restored from the last run usually still work.
    const bool firstTime = !state().valid;
    const auto isNo = [](const Result<void> &result) {
        return !result && (result.error().code == Errc::SignedOut || result.error().code == Errc::Refused);
    };
    Result<void> done = authenticate(firstTime);
    if (isNo(done) && m_http.pause(kSecondThoughts))
        done = authenticate(false);
    if (!done) {
        // Only a plain "no" ends the session. Anything else may be Apple having
        // a bad day, and signing in again would not help.
        if (isNo(done)) {
            qCWarning(lcSession) << "The session has ended:" << done.error().message;
            {
                std::lock_guard lock(m_mutex);
                m_state.valid = false;
                m_state.sessionToken.clear();
            }
            if (onSignedOut)
                onSignedOut();
            return fail(Errc::SignedOut, done.error().message);
        }
        return done;
    }

    const bool approved = std::ranges::any_of(m_http.cookies(), [](const QByteArray &line) {
        return line.contains("X-APPLE-WEBAUTH-PCS-Documents");
    });
    if (state().approvalRequired && !approved) {
        {
            std::lock_guard lock(m_mutex);
            m_state.valid = false;
        }
        m_approving = true;
        if (onApprovalNeeded)
            onApprovalNeeded();
        return fail(waiting);
    }
    m_disapproved = false;

    ++m_generation;
    qCInfo(lcSession) << (firstTime ? "Connected" : "Session renewed");
    if (onChanged)
        onChanged();
    return {};
}

// With Advanced Data Protection the keys stay on the user's devices, and one of
// them has to agree before the web may see the files.
Result<void> Session::awaitApproval()
{
    Result<void> granted = fail(Errc::Refused, u"No device approved the access"_s);
    for (int attempt = 0; attempt < 30; ++attempt) {
        if (attempt > 0 && !m_http.pause(std::chrono::seconds(10))) {
            granted = fail(Errc::Network, u"shutting down"_s);
            break;
        }
        if (!signedIn()) {
            granted = fail(Errc::SignedOut, u"not signed in"_s);
            break;
        }
        const auto answer = setup(u"requestPCS"_s, QJsonObject{{"appName"_L1, u"iclouddrive"_s},
                                                               {"derivedFromUserAction"_L1, attempt == 0}});
        if (answer && (*answer)["status"_L1] == "success"_L1) {
            granted = {};
            break;
        }
        // The question may have arrived on the device nevertheless.
        if (!answer && !answer.error().transient()) {
            granted = fail(answer.error());
            break;
        }
    }
    m_disapproved = !granted && granted.error().code == Errc::Refused;
    m_approving = false;
    return granted;
}

Result<QJsonValue> Session::call(const ApiCall &call)
{
    const auto started = std::chrono::steady_clock::now();
    Error last{.code = Errc::Network};
    // Once an attempt may have got through, what becomes of later ones does not
    // change that.
    bool unclear = false;
    const auto giveUp = [&unclear](Error error) {
        error.unclear = unclear;
        error.rejected = error.rejected && !unclear;
        return fail(std::move(error));
    };

    for (int attempt = 0;; ++attempt) {
        if (attempt > 0) {
            const bool busy = last.rejected && last.code == Errc::Server;
            if (attempt >= (busy ? kAttemptsWhenBusy : kAttempts) || last.retryAfter > kLongestPause
                || std::chrono::steady_clock::now() - started > kPatience)
                return giveUp(last);
            // Not all at the same moment again.
            const int delay = 300 << std::min(attempt - 1, 4);
            const int wanted = std::max(last.retryAfter * 1000, delay);
            if (!m_http.pause(std::chrono::milliseconds(wanted + QRandomGenerator::global()->bounded(delay))))
                return giveUp(last);
        }
        if (call.cancel && call.cancel->cancelled())
            return giveUp({.code = Errc::Cancelled, .message = u"cancelled"_s});

        if (!m_http.awaitConnection(call.grace, call.cancel))
            return giveUp({.code = Errc::Network, .message = u"no connection"_s, .rejected = true});

        const unsigned generation = m_generation;
        if (auto ready = ensure(); !ready)
            return giveUp(ready.error());

        const State state = this->state();
        QList<std::pair<QString, QString>> query = call.query;
        query.append({u"dsid"_s, state.dsid});
        HttpRequest request = prepare(state.endpoints[call.service] + call.path, query, call.body);
        request.method = call.method;
        if (call.method == "GET")
            request.body.clear();
        request.cancel = call.cancel;
        request.grace = call.grace;
        request.once = !call.repeatable;

        auto response = m_http.perform(request);
        if (!response) {
            last = response.error();
            unclear = unclear || !last.rejected;
            if (!last.transient() || !(call.repeatable || last.rejected))
                return giveUp(last);
            continue;
        }
        if (response->ok()) {
            const QJsonDocument json = QJsonDocument::fromJson(response->body);
            if (isFromApple(*response))
                return json.isArray() ? QJsonValue(json.array()) : QJsonValue(json.object());
        }

        last = errorFromResponse(*response);
        if (isFromApple(*response) && (isExpired(response->status) || response->status == 423)) {
            // Refused before anything was done, so repeating is always fine.
            if (auto renewed = renew(generation); !renewed)
                return giveUp(renewed.error());
            last.code = Errc::Server;
            last.rejected = true;
            continue;
        }
        if (last.code != Errc::Server)
            return giveUp(last);
        unclear = unclear || !last.rejected;
        if (!call.repeatable && !last.rejected)
            return giveUp(last);
    }
}

} // namespace icloud
