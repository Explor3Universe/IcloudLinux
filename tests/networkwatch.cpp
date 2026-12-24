// SPDX-License-Identifier: GPL-3.0-or-later
//
// Lets networks come and go and compares what NetworkWatch makes of it. Starts
// itself once more in a network namespace, where that harms nobody. Skipped
// where the system does not allow one, or has no "ip" program.
#include "daemon/networkwatch.h"

#include <QCoreApplication>
#include <QDebug>
#include <QElapsedTimer>
#include <QEventLoop>
#include <QProcess>

#include <unistd.h>

using namespace Qt::StringLiterals;

namespace {

int failures = 0;

bool ip(const QString &arguments)
{
    return QProcess::execute(u"ip"_s, arguments.split(u' ')) == 0;
}

void expect(bool condition, const char *what)
{
    qInfo("%s %s", condition ? "ok  " : "FAIL", what);
    failures += !condition;
}

} // namespace

int main(int argc, char *argv[])
{
    if (argc < 2) {
        if (::system("unshare -rn ip link add probe type dummy 2>/dev/null") == 0)
            ::execlp("unshare", "unshare", "-rn", argv[0], "inside", nullptr);
        qInfo("skipped: no network namespaces here");
        return 77;
    }
    QCoreApplication app(argc, argv);
    icloud::NetworkWatch watch({QHostAddress(u"17.248.0.1"_s), QHostAddress(u"2620:149::1"_s)});
    int told = 0;
    QObject::connect(&watch, &icloud::NetworkWatch::changed, &app, [&told] { ++told; });
    const auto after = [&](const QStringList &commands) {
        told = 0;
        for (const QString &command : commands)
            expect(ip(command), qPrintable(u"ip "_s + command));
        for (QElapsedTimer time = [] { QElapsedTimer t; t.start(); return t; }(); time.elapsed() < 900;)
            app.processEvents(QEventLoop::WaitForMoreEvents, 50);
        return told;
    };

    expect(!watch.reachable(), "no network at the start");
    expect(after({u"link add wifi type dummy"_s, u"link set wifi up"_s, u"addr add 10.1.0.2/24 dev wifi"_s}) == 0,
           "an address alone leads nowhere");
    expect(after({u"route add default via 10.1.0.1 metric 600"_s}) == 1 && watch.reachable(), "network, told once");
    auto good = watch.judge();
    expect(good("10.1.0.2") && good("127.0.0.1") && !good("10.9.9.9") && !good({}), "judges connections");

    expect(after({u"link add bridge type dummy"_s, u"addr add 172.17.0.1/16 dev bridge"_s, u"link set bridge up"_s}) == 0,
           "a bridge of containers is none of our business");

    expect(after({u"link add vpn type dummy"_s, u"link set vpn up"_s, u"addr add 10.8.0.2/32 dev vpn"_s,
                  u"route add 0.0.0.0/1 dev vpn"_s}) == 1, "a VPN takes over");
    good = watch.judge();
    expect(good("10.8.0.2") && !good("10.1.0.2"), "connections from before are dead");
    expect(after({u"link del vpn"_s}) == 1 && watch.judge()("10.1.0.2"), "and leaves again");

    expect(after({u"-6 addr add 2001:db8::2/64 dev wifi nodad"_s, u"-6 route add default dev wifi"_s}) == 1,
           "IPv6 comes on top");
    good = watch.judge();
    expect(good("2001:db8::2") && good("10.1.0.2"), "both work side by side");
    expect(after({u"-6 addr add 2001:db8::3/64 dev wifi nodad"_s, u"-6 addr del 2001:db8::3/64 dev wifi"_s}) == 0,
           "a spare address comes and goes");

    expect(after({u"link set wifi down"_s}) == 1 && !watch.reachable(), "network lost");
    expect(after({u"link set wifi up"_s, u"addr replace 10.2.0.7/24 dev wifi"_s, u"route add default via 10.2.0.1"_s}) == 1
               && watch.reachable(), "another network");
    qInfo("%d failures", failures);
    return failures ? 1 : 0;
}
