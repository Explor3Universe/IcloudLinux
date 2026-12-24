// SPDX-License-Identifier: GPL-3.0-or-later
//
// Signs in on Apple's own page. The password, the code from the iPhone or a
// security key go straight to Apple; this program never looks at them. Once
// Apple lets the user in, it prints the session as JSON and leaves.
#include <KLocalizedString>

#include <QApplication>
#include <QHBoxLayout>
#include <QIcon>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QLocale>
#include <QMap>
#include <QNetworkCookie>
#include <QProgressBar>
#include <QRegularExpression>
#include <QTimer>
#include <QVBoxLayout>
#include <QWebEngineCookieStore>
#include <QWebEnginePage>
#include <QWebEngineProfile>
#include <QWebEngineSettings>
#include <QWebEngineUrlRequestInterceptor>
#include <QWebEngineView>

#include <algorithm>
#include <cstdio>

using namespace Qt::StringLiterals;

namespace {

bool isAppleHost(const QString &host)
{
    static const QStringList domains{u"apple.com"_s, u"icloud.com"_s, u"icloud.com.cn"_s,
                                     u"cdn-apple.com"_s, u"apple-cloudkit.com"_s, u"icloud-content.com"_s};
    return std::ranges::any_of(domains, [&host](const QString &domain) {
        return host == domain || host.endsWith(u'.' + domain);
    });
}

// Watches for the request with which the page itself opens the iCloud session.
class LoginWatcher : public QWebEngineUrlRequestInterceptor
{
    Q_OBJECT
public:
    using QWebEngineUrlRequestInterceptor::QWebEngineUrlRequestInterceptor;

    void interceptRequest(QWebEngineUrlRequestInfo &info) override
    {
        const QUrl url = info.requestUrl();
        if (url.scheme().startsWith("http"_L1) && !isAppleHost(url.host())) {
            info.block(true); // nobody else has any business on this page
            return;
        }
        if (info.requestMethod() != "POST" || !url.path().endsWith("/accountLogin"_L1)
            || !url.host().startsWith("setup.icloud.com"_L1))
            return;
        QIODevice *body = info.requestBody();
        if (!body || !(body->isOpen() || body->open(QIODevice::ReadOnly)))
            return;
        const QJsonObject json = QJsonDocument::fromJson(body->readAll()).object();
        const QString token = json["dsWebAuthToken"_L1].toString();
        if (!token.isEmpty()) {
            Q_EMIT seen(token, json["trustToken"_L1].toString(), json["accountCountryCode"_L1].toString(),
                        url.host().mid(6));
        }
    }

Q_SIGNALS:
    void seen(const QString &token, const QString &trust, const QString &country, const QString &domain);
};

QByteArray netscapeLine(const QNetworkCookie &cookie)
{
    const QString domain = cookie.domain();
    const QByteArrayList fields{
        (cookie.isHttpOnly() ? "#HttpOnly_" : "") + domain.toUtf8(),
        domain.startsWith(u'.') ? "TRUE" : "FALSE",
        cookie.path().toUtf8(),
        cookie.isSecure() ? "TRUE" : "FALSE",
        QByteArray::number(cookie.isSessionCookie() ? 0 : cookie.expirationDate().toSecsSinceEpoch()),
        cookie.name(),
        cookie.value(),
    };
    return fields.join('\t');
}

class LoginWindow : public QWidget
{
    Q_OBJECT
public:
    LoginWindow()
        : m_profile(new QWebEngineProfile(this)) // off the record: leaves nothing behind
        , m_view(new QWebEngineView(m_profile, this))
        , m_progress(new QProgressBar(this))
    {
        setWindowTitle(i18n("Sign in to iCloud"));
        resize(900, 760);

        auto *hint = new QLabel(i18n("This is Apple's own page. When asked, choose <b>Trust</b> for this browser, "
                                     "so that you stay signed in."));
        hint->setWordWrap(true);
        hint->setMargin(10);
        m_progress->setTextVisible(false);
        m_progress->setFixedHeight(3);

        auto *layout = new QVBoxLayout(this);
        layout->setContentsMargins({});
        layout->setSpacing(0);
        layout->addWidget(hint);
        layout->addWidget(m_progress);
        layout->addWidget(m_view, 1);

        // Apple turns away browsers it does not know.
        QString agent = m_profile->httpUserAgent();
        static const QRegularExpression engine(u" QtWebEngine/[^ ]+"_s);
        m_profile->setHttpUserAgent(agent.remove(engine));
        m_profile->setHttpAcceptLanguage(QLocale().uiLanguages().join(u','));

        auto *watcher = new LoginWatcher(this);
        connect(watcher, &LoginWatcher::seen, this, &LoginWindow::sessionSeen, Qt::QueuedConnection);
        m_profile->setUrlRequestInterceptor(watcher);
        connect(m_profile->cookieStore(), &QWebEngineCookieStore::cookieAdded, this,
                [this](const QNetworkCookie &cookie) {
                    m_cookies.insert(cookie.domain() + u'|' + cookie.path() + u'|'
                                         + QString::fromUtf8(cookie.name()),
                                     cookie);
                    if (cookie.name() == "X-APPLE-WEBAUTH-TOKEN")
                        finishSoon();
                });

        m_finish.setSingleShot(true);
        m_finish.setInterval(700); // the rest of the cookies come along with this one
        connect(&m_finish, &QTimer::timeout, this, &LoginWindow::finish);

        connect(m_view, &QWebEngineView::loadProgress, m_progress, &QProgressBar::setValue);
        connect(m_view, &QWebEngineView::loadFinished, this, [this] {
            m_progress->setValue(0);
            openForm();
        });
        m_view->load(QUrl(u"https://www.icloud.com/iclouddrive/"_s));
    }

private:
    // Straight to the form. The page builds itself after loading, so look for
    // the button a few times. If Apple renames it, the user clicks instead.
    void openForm()
    {
        m_view->page()->runJavaScript(uR"((() => {
            let tries = 0;
            const timer = setInterval(() => {
                const button = document.querySelector('.sign-in-button');
                if (button) button.click();
                if (button || ++tries > 40) clearInterval(timer);
            }, 250);
        })())"_s);
    }

    void sessionSeen(const QString &token, const QString &trust, const QString &country, const QString &domain)
    {
        m_token = token;
        m_trust = trust;
        m_country = country;
        m_domain = domain;
        finishSoon();
    }

    void finishSoon()
    {
        const bool authorized = std::ranges::any_of(
            m_cookies, [](const QNetworkCookie &cookie) { return cookie.name() == "X-APPLE-WEBAUTH-TOKEN"; });
        if (authorized && !m_token.isEmpty())
            m_finish.start();
    }

    void finish()
    {
        QJsonArray cookies;
        for (const QNetworkCookie &cookie : std::as_const(m_cookies)) {
            if (cookie.domain().endsWith(m_domain))
                cookies.append(QString::fromUtf8(netscapeLine(cookie)));
        }
        const QJsonObject session{
            {"sessionToken"_L1, m_token}, {"trustToken"_L1, m_trust}, {"country"_L1, m_country},
            {"domain"_L1, m_domain},      {"cookies"_L1, cookies},
        };
        const QByteArray json = QJsonDocument(session).toJson(QJsonDocument::Compact);
        std::fwrite(json.constData(), 1, size_t(json.size()), stdout);
        std::fflush(stdout);
        qApp->exit(0);
    }

    void closeEvent(QCloseEvent *) override { qApp->exit(1); }

    QWebEngineProfile *m_profile;
    QWebEngineView *m_view;
    QProgressBar *m_progress;
    QMap<QString, QNetworkCookie> m_cookies;
    QTimer m_finish;
    QString m_token;
    QString m_trust;
    QString m_country;
    QString m_domain;
};

} // namespace

int main(int argc, char *argv[])
{
    QApplication app(argc, argv);
    app.setApplicationName(u"linuxicloud-login"_s);
    app.setDesktopFileName(u"io.github.Explor3Universe.LinuxIcloud"_s);
    app.setWindowIcon(QIcon::fromTheme(u"folder-cloud"_s));
    app.setQuitOnLastWindowClosed(false);
    KLocalizedString::setApplicationDomain("linuxicloud");

    LoginWindow window;
    window.show();
    return app.exec();
}

#include "main.moc"
