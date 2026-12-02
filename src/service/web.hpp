// SPDX-License-Identifier: GPL-3.0-or-later
// A small HTTP server: the control page and the JSON API. It never touches
// the radio; it only calls the thread-safe parts of Service.
#pragma once

#include <atomic>
#include <condition_variable>
#include <mutex>
#include <string>
#include <string_view>
#include <thread>

#include "core/ports/usb_directory.hpp"
#include "service/log_buffer.hpp"

namespace sono
{

class Service;

// the port the server listens on, and what the console's home screen entry opens
constexpr int kDefaultPort = 8686;

// what a route answers
struct HttpResponse
{
    int code = 200;
    const char* contentType = "application/json";
    std::string body;
    // "no-store" for the API; the home screen tile needs the page and its
    // manifest to be kept by the console's browser (see /sono.appcache).
    const char* cache = "no-store";
};

class HttpServer
{
  public:
    // `page`: the control page served at "/"
    HttpServer(Service& service, IUsbDirectory& usb, LogBuffer& log, std::string_view page, int port);
    ~HttpServer();

    // Listens on the configured port. False if it is in use (the caller
    // keeps retrying; see Service::run()).
    bool start();
    // Stops accepting, then waits for the requests being served. Safe to
    // call more than once.
    void stop();
    // Whether start() listens on the loopback address only (this console)
    // instead of on every address. Takes effect at the next start().
    void setLocalOnly(bool localOnly)
    {
        m_localOnly.store(localOnly);
    }

    // The port in use; 0 while not listening.
    int port() const
    {
        return m_port.load();
    }

    // True when the listening socket died after a network down/up. The
    // service restarts the server when it sees this.
    bool failed() const
    {
        return m_failed.load();
    }

    // Test hook: pretend the listening socket failed, so the service's
    // recovery path can be exercised on a PC.
    void failForTest()
    {
        m_failed.store(true);
    }

  private:
    void acceptLoop();
    // Serves one connection on its own thread and closes it.
    void serve(int socketFd);
    // Gives the connection's slot back and wakes stop() when none is left.
    void finishConnection();
    // Takes a slot; false when kMaxConnections are in use (the caller answers 503).
    bool reserveConnection();
    // The answer to one request.
    HttpResponse route(std::string_view method, std::string_view path, std::string_view query);
    HttpResponse routeGet(std::string_view path, std::string_view query);
    std::string adaptersJson();
    std::string logJson(std::string_view query);

    static constexpr int kMaxConnections = 8;

    Service& m_service;
    IUsbDirectory& m_usb;
    LogBuffer& m_log;
    std::string_view m_page;
    int m_wantedPort;
    int m_listenFd = -1;
    std::atomic<int> m_port{0};
    std::atomic<bool> m_localOnly{false};
    std::atomic<bool> m_failed{false};
    std::thread m_acceptThread;
    std::atomic<bool> m_stopping{false};

    // number of connections being served
    std::atomic<int> m_active{0};
    std::mutex m_idleMutex;
    std::condition_variable m_idle;
};

} // namespace sono
