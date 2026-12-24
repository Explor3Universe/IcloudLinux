// SPDX-License-Identifier: GPL-3.0-or-later
#include "multiplexer.h"

#include "http.h"

#include <curl/curl.h>

#include <algorithm>

namespace icloud {

namespace {

using namespace std::chrono_literals;

// Kept open this long after the last request, for the next click.
constexpr std::chrono::milliseconds kIdle = 2min;
constexpr std::chrono::milliseconds kForever = 24h;
// Browsers use as many where the server speaks no HTTP/2.
constexpr long kPerHost = 6;

} // namespace

Multiplexer::Multiplexer(std::function<void()> onIdle) : m_onIdle(std::move(onIdle)), m_multi(curl_multi_init())
{
    curl_multi_setopt(m_multi, CURLMOPT_PIPELINING, long(CURLPIPE_MULTIPLEX));
    curl_multi_setopt(m_multi, CURLMOPT_MAX_HOST_CONNECTIONS, kPerHost);
    m_thread = std::thread([this] { work(); });
}

Multiplexer::~Multiplexer()
{
    stop();
    m_thread.join();
    curl_multi_cleanup(m_multi);
}

void Multiplexer::wake()
{
    curl_multi_wakeup(m_multi);
}

int Multiplexer::run(CURL *curl, const CancelToken *cancel)
{
    Ride ride{curl};
    std::unique_lock lock(m_mutex);
    if (m_stopped)
        return CURLE_ABORTED_BY_CALLBACK;
    m_boarding.push_back(&ride);
    wake();
    while (!ride.done) {
        if (!cancel) {
            m_finished.wait(lock);
            continue;
        }
        m_finished.wait_for(lock, 100ms);
        if (!ride.leaving && cancel->cancelled()) {
            ride.leaving = m_someoneLeaves = true;
            wake();
        }
    }
    return ride.code;
}

void Multiplexer::renew(StillGood judge)
{
    {
        std::lock_guard lock(m_mutex);
        m_renew = true;
        m_judge = std::move(judge);
    }
    wake();
}

void Multiplexer::stop()
{
    {
        std::lock_guard lock(m_mutex);
        m_stopped = true;
    }
    wake();
}

void Multiplexer::finish(Ride *ride, int code)
{
    curl_multi_remove_handle(m_multi, ride->curl);
    std::erase(m_riding, ride);
    {
        std::lock_guard lock(m_mutex);
        std::erase(m_boarding, ride);
        ride->code = code;
        ride->done = true;
    }
    // From here on the ride may be gone.
    m_finished.notify_all();
}

void Multiplexer::work()
{
    bool open = false; // there may be connections
    auto lastUse = std::chrono::steady_clock::now();
    for (;;) {
        bool renew = false;
        bool stopped = false;
        StillGood judge;
        std::vector<Ride *> boarding;
        std::vector<Ride *> leaving;
        {
            std::lock_guard lock(m_mutex);
            boarding.swap(m_boarding);
            stopped = m_stopped;
            renew = std::exchange(m_renew, false);
            judge = std::exchange(m_judge, {});
            if (std::exchange(m_someoneLeaves, false) || stopped) {
                for (const auto &rides : {m_riding, boarding})
                    std::ranges::copy_if(rides, std::back_inserter(leaving),
                                         [stopped](const Ride *ride) { return ride->leaving || stopped; });
            }
        }
        for (Ride *ride : leaving) {
            std::erase(boarding, ride);
            finish(ride, CURLE_ABORTED_BY_CALLBACK);
        }
        if (stopped)
            return;

        if (renew) {
            if (judge) {
                for (Ride *ride : std::vector(m_riding)) {
                    const char *address = nullptr;
                    curl_easy_getinfo(ride->curl, CURLINFO_LOCAL_IP, &address);
                    if (!judge(address))
                        finish(ride, CURLE_RECV_ERROR);
                }
            }
            curl_multi_setopt(m_multi, CURLMOPT_NETWORK_CHANGED, CURLMNWC_CLEAR_CONNS | CURLMNWC_CLEAR_DNS);
        }
        for (Ride *ride : boarding) {
            open = true;
            lastUse = std::chrono::steady_clock::now();
            m_riding.push_back(ride);
            if (curl_multi_add_handle(m_multi, ride->curl) != CURLM_OK)
                finish(ride, CURLE_FAILED_INIT);
        }

        int running = 0;
        curl_multi_perform(m_multi, &running);
        int left = 0;
        while (const CURLMsg *message = curl_multi_info_read(m_multi, &left)) {
            if (message->msg != CURLMSG_DONE)
                continue;
            const CURLcode code = message->data.result;
            const auto ride = std::ranges::find(m_riding, message->easy_handle, &Ride::curl);
            if (ride != m_riding.end())
                finish(*ride, code);
        }

        // libcurl returns earlier whenever it has something to do itself.
        const auto now = std::chrono::steady_clock::now();
        auto patience = kForever;
        if (!m_riding.empty()) {
            lastUse = now;
        } else if (open) {
            patience = std::chrono::ceil<std::chrono::milliseconds>(lastUse + kIdle - now);
            if (patience <= 0ms) {
                curl_multi_setopt(m_multi, CURLMOPT_NETWORK_CHANGED, CURLMNWC_CLEAR_CONNS);
                open = false;
                m_onIdle();
                continue; // to let libcurl say goodbye
            }
        }
        curl_multi_poll(m_multi, nullptr, 0, int(patience.count()), nullptr);
    }
}

} // namespace icloud
