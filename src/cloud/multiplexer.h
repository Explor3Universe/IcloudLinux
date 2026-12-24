// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <QByteArray>

#include <atomic>
#include <condition_variable>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <thread>
#include <vector>

typedef void CURL;

namespace icloud {

class CancelToken;

// Whether a connection that starts at this address of ours can still work.
using StillGood = std::function<bool(const QByteArray &localAddress)>;

// Runs the small requests of any number of threads side by side over one
// connection per server, the way browsers do. A thread of its own looks after
// the connections; it sleeps while there is nothing to do.
class Multiplexer
{
public:
    // Told when the connections have been idle for so long that they are closed.
    explicit Multiplexer(std::function<void()> onIdle);
    ~Multiplexer();
    Multiplexer(const Multiplexer &) = delete;
    Multiplexer &operator=(const Multiplexer &) = delete;

    // Blocks until the prepared handle is through. Returns a CURLcode.
    int run(CURL *curl, const CancelToken *cancel);

    // Later requests open new connections. With a judge, the ones under way on
    // a connection that is no good any more fail right now.
    void renew(StillGood judge = {});
    // For good.
    void stop();

private:
    struct Ride {
        CURL *curl;
        int code = 0;
        bool leaving = false;
        bool done = false;
    };

    void work();
    void finish(Ride *ride, int code);
    void wake();

    const std::function<void()> m_onIdle;
    void *m_multi;
    std::mutex m_mutex;
    std::condition_variable m_finished;
    std::vector<Ride *> m_boarding;
    bool m_someoneLeaves = false;
    bool m_renew = false;
    StillGood m_judge;
    bool m_stopped = false;
    std::vector<Ride *> m_riding; // of the thread alone
    std::thread m_thread;
};

} // namespace icloud
