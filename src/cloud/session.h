// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "http.h"

#include <QHash>
#include <QJsonObject>
#include <QJsonValue>

#include <mutex>

namespace icloud {

// What the sign-in window hands over once Apple's own page has let the user in.
struct BrowserLogin {
    QString sessionToken; // "dsWebAuthToken"
    QString trustToken;
    QString country;
    QString domain; // "icloud.com" or "icloud.com.cn"
    QList<QByteArray> cookies;
};

struct Account {
    QString name;
    QString email;
};

enum class Endpoint { Drive, Documents, Account };

struct ApiCall {
    Endpoint service = Endpoint::Drive;
    QByteArray method = "POST";
    QString path;
    QList<std::pair<QString, QString>> query;
    QJsonValue body = QJsonValue::Undefined;
    // Repeating the call does no harm, even if the first one got through.
    bool repeatable = true;
    CancelPtr cancel;
};

// A signed-in iCloud web session: cookies, tokens, and the addresses of the
// servers this account lives on. Renews itself when Apple expires the cookies.
class Session
{
public:
    explicit Session(HttpClient &http);

    // Called from whichever thread noticed.
    std::function<void()> onChanged; // worth saving
    std::function<void()> onSignedOut; // Apple wants the user to sign in again
    std::function<void()> onApprovalNeeded; // Advanced Data Protection
    std::function<void()> onApproved;

    bool restore(const QJsonObject &saved);
    QJsonObject save() const;

    Result<void> signIn(const BrowserLogin &login);
    void signOut();

    bool signedIn() const;
    Account account() const;
    // Tells accounts apart. Known even before the first connection.
    QString accountId() const;

    // Makes sure the session works. Cheap once it does.
    Result<void> ensure();
    Result<QJsonValue> call(const ApiCall &call);

private:
    struct State {
        QString sessionToken;
        QString trustToken;
        QString country;
        QString domain;
        QString clientId;
        QString dsid;
        Account account;
        QHash<Endpoint, QString> endpoints;
        bool approvalRequired = false;
        bool valid = false;
    };

    Result<void> renew(unsigned seenGeneration);
    Result<void> login();
    Result<void> validate();
    Result<void> requestApproval();
    Result<QJsonObject> setup(const QString &path, const QJsonValue &body);
    void adopt(const QJsonObject &loginAnswer);
    HttpRequest prepare(const QString &url, const QList<std::pair<QString, QString>> &query,
                        const QJsonValue &body) const;
    State state() const;

    HttpClient &m_http;
    mutable std::mutex m_mutex; // guards m_state
    State m_state;
    std::mutex m_renewing; // one renewal at a time
    std::atomic_uint m_generation = 0; // grows with every renewal
};

// Turns a non-2xx answer into an error.
Error errorFromResponse(const HttpResponse &response);

} // namespace icloud
