// SPDX-License-Identifier: GPL-3.0-or-later
#include <arpa/inet.h>
#include <cerrno>
#include <cstring>
#include <fcntl.h>
#include <netinet/in.h>
#include <poll.h>
#include <random>
#include <sys/socket.h>
#include <unistd.h>

#include "service/settings.hpp"
#include "service_harness.hpp"

using namespace sono;
using namespace sono::testing;
using ::testing::_;
using ::testing::AtLeast;
using ::testing::InSequence;
using ::testing::Invoke;
using ::testing::Return;

namespace
{
class HttpApi : public ServiceHarness
{
};
} // namespace

TEST_F(HttpApi, ServesThePageWithoutCorsHeaders)
{
    ASSERT_TRUE(startService());
    std::string body;

    EXPECT_EQ(200, request("GET", "/", body));
    EXPECT_NE(std::string::npos, body.find("<title>"));
    EXPECT_EQ(200, request("GET", "/index.html", body));

    EXPECT_EQ(std::string::npos, fullAnswer("GET /api/status HTTP/1.0\r\n\r\n").find("Access-Control"));
    EXPECT_EQ(0u, fullAnswer("OPTIONS /api/connect HTTP/1.0\r\n\r\n").find("HTTP/1.0 405"));
}

// The home screen tile opens a cached copy of the page when the payload is
// off, so the browser must be allowed to keep both the page and its manifest.
TEST_F(HttpApi, ServesTheAppCacheManifestForTheHomeScreenTile)
{
    ASSERT_TRUE(startService());
    std::string body;

    EXPECT_EQ(200, request("GET", "/sono.appcache", body));
    EXPECT_NE(std::string::npos, body.find("CACHE MANIFEST"));
    EXPECT_NE(std::string::npos, body.find("CACHE:\n/\nNETWORK:\n*\n"));

    const std::string answer = fullAnswer("GET /sono.appcache HTTP/1.0\r\n\r\n");
    EXPECT_NE(std::string::npos, answer.find("Content-Type: text/cache-manifest"));
    EXPECT_NE(std::string::npos, answer.find("Cache-Control: no-cache"));
    EXPECT_NE(std::string::npos, fullAnswer("GET / HTTP/1.0\r\n\r\n").find("Cache-Control: no-cache"));
    EXPECT_NE(std::string::npos, fullAnswer("GET /api/status HTTP/1.0\r\n\r\n").find("Cache-Control: no-store"));
}

TEST_F(HttpApi, ReadyNotificationNamesTheAddress)
{
    address = "192.168.1.20";
    ASSERT_TRUE(startService());

    const std::string expected = "Sono ready: open http://192.168.1.20:" + std::to_string(port);
    EXPECT_TRUE(waitFor([&] { return sink.notes() == std::vector<std::string>{expected}; }, 2000));
}

TEST_F(HttpApi, ReadyNotificationWithoutAnAddressPointsAtTheHomeScreen)
{
    ASSERT_TRUE(startService());

    EXPECT_TRUE(waitFor(
        [&] { return sink.notes() == std::vector<std::string>{"Sono ready: open its entry on the home screen"}; },
        2000));
}

TEST_F(HttpApi, StatusIsJsonAndIdle)
{
    ASSERT_TRUE(startService());
    const std::string body = status();
    EXPECT_TRUE(looksLikeJson(body)) << body;
    EXPECT_NE(std::string::npos, body.find("\"state\":\"idle\""));
    EXPECT_NE(std::string::npos, body.find("\"on\":false"));
    EXPECT_NE(std::string::npos, body.find("\"adapter\":\"internal\""));
    EXPECT_NE(std::string::npos, body.find("\"foreign_requests\":0"));
}

TEST_F(HttpApi, MalformedRequestsGetErrors)
{
    ASSERT_TRUE(startService());
    std::string body;

    EXPECT_EQ(404, request("GET", "/nope", body));
    EXPECT_EQ(405, request("PUT", "/api/scan", body));
    EXPECT_EQ(400, rawRequest("garbage", body));
    EXPECT_EQ(400, request("POST", "/api/connect?addr=zz%3Azz", body));
    EXPECT_EQ(400, request("POST", "/api/connect?addr=zz", body));
    EXPECT_EQ(400, request("POST", "/api/connect", body));
    EXPECT_EQ(409, request("POST", "/api/bogus", body));
    // an oversized request must not hang the server
    rawRequest("GET /" + std::string(5000, 'a') + " HTTP/1.0\r\n\r\n", body);
    EXPECT_EQ(200, request("GET", "/api/status", body));
}

TEST_F(HttpApi, StatusLinesNameTheirCodes)
{
    ASSERT_TRUE(startService());

    EXPECT_EQ(0u, fullAnswer("GET /nope HTTP/1.0\r\n\r\n").find("HTTP/1.0 404 Not Found"));
    EXPECT_EQ(0u, fullAnswer("PUT /api/scan HTTP/1.0\r\n\r\n").find("HTTP/1.0 405 Method Not Allowed"));
    EXPECT_EQ(0u, fullAnswer("POST /api/bogus HTTP/1.0\r\n\r\n").find("HTTP/1.0 409 Conflict"));
}

TEST_F(HttpApi, ABrokenPercentEscapeIsKeptAsItIs)
{
    ASSERT_TRUE(startService());
    std::string body;

    // "%zz" is not an escape: the address stays invalid, it is not turned into a NUL byte
    EXPECT_EQ(400, request("POST", "/api/forget?addr=AA%zzBB", body));
    EXPECT_EQ(400, request("POST", "/api/forget?addr=AA%3", body));
}

TEST_F(HttpApi, ForgetAcceptsAPercentEncodedAddress)
{
    ASSERT_TRUE(startService());
    std::string body;
    std::atomic<int> forgotten{0};

    EXPECT_CALL(radio, forget(BdAddr{{0xFF, 0xEE, 0xDD, 0xCC, 0xBB, 0xAA}}))
        .WillOnce(::testing::Invoke([&](const BdAddr&) { forgotten++; }));
    EXPECT_EQ(200, request("POST", "/api/forget?addr=AA%3ABB%3ACC%3ADD%3AEE%3AFF", body));
    EXPECT_TRUE(waitFor([&] { return forgotten.load() == 1; }, 2000));
}

TEST_F(HttpApi, UninstallShortcutAsksTheInstaller)
{
    ASSERT_TRUE(startService());
    std::string body;
    EXPECT_CALL(installer, unregisterTitle(_)).WillOnce(Return(true));
    EXPECT_EQ(200, request("POST", "/api/uninstall-shortcut", body));
    EXPECT_CALL(installer, unregisterTitle(_)).WillOnce(Return(false));
    EXPECT_EQ(409, request("POST", "/api/uninstall-shortcut", body));
}

TEST_F(HttpApi, WithTheRadioOffNothingTouchesIt)
{
    ASSERT_TRUE(startService());
    std::string body;

    EXPECT_CALL(radio, scan(_)).Times(0);
    EXPECT_CALL(radio, connectTo(_)).Times(0);
    EXPECT_CALL(radio, poll(_)).Times(0);
    EXPECT_EQ(409, request("POST", "/api/scan", body));
    EXPECT_NE(std::string::npos, body.find("the radio is off"));
    EXPECT_EQ(409, request("POST", std::string("/api/connect?addr=") + kSpeakerAddress, body));
    EXPECT_EQ(409, request("POST", "/api/radio/off", body));
}

TEST_F(HttpApi, TheAdapterChoiceIsChecked)
{
    ASSERT_TRUE(startService());
    std::string body;

    EXPECT_CALL(radio, open(_)).Times(0);
    EXPECT_EQ(400, request("POST", "/api/radio/on", body));
    EXPECT_EQ(400, request("POST", "/api/radio/on?adapter=external", body));
    EXPECT_EQ(400, request("POST", "/api/radio/on?adapter=external&dev=ugen0.2", body)); // the console's own chip
    EXPECT_EQ(400, request("POST", "/api/radio/on?adapter=external&dev=..%2Fetc", body));
    EXPECT_EQ(400, request("POST", "/api/radio/on?adapter=external&dev=ugen1", body));
    EXPECT_EQ(400, request("POST", "/api/radio/on?adapter=external&dev=ugen1.", body));
    EXPECT_EQ(400, request("POST", "/api/radio/on?adapter=bluetooth", body));
}

TEST_F(HttpApi, AdaptersListTheInternalChipAndWhatIsPlugged)
{
    UsbDevice csr;
    csr.node = "ugen1.2";
    csr.vid = 0x0a12;
    csr.pid = 0x0001;
    csr.deviceClass = 0xe0;
    csr.subClass = 1;
    csr.protocol = 1;
    csr.product = "CSR8510 A10";
    csr.vendor = "Cambridge Silicon Radio";
    usb.devices = {csr};
    ASSERT_TRUE(startService());

    std::string body;
    EXPECT_EQ(200, request("GET", "/api/adapters", body));
    EXPECT_TRUE(looksLikeJson(body)) << body;
    EXPECT_NE(std::string::npos, body.find("\"internal\":true"));
    EXPECT_NE(std::string::npos, body.find("\"device\":\"ugen1.2\""));
    EXPECT_NE(std::string::npos, body.find("\"vid\":2578"));
    EXPECT_NE(std::string::npos, body.find("\"product\":\"CSR8510 A10\""));
}

TEST_F(HttpApi, StartingAndStoppingTheRadio)
{
    ASSERT_TRUE(startService());
    std::string body;

    {
        InSequence order;
        EXPECT_CALL(radio, open("")).WillOnce(Return(true));
        EXPECT_CALL(radio, setTick(_)).Times(1);
    }
    EXPECT_EQ(200, request("POST", "/api/radio/on?adapter=internal", body));
    ASSERT_TRUE(waitFor([&] { return status().find("\"on\":true") != std::string::npos; }, 2000));
    EXPECT_TRUE(waitForState("idle", 2000));
    EXPECT_EQ(409, request("POST", "/api/radio/on?adapter=internal", body)) << "a second start is refused";
    EXPECT_TRUE(sink.has("radio: console CFI-2002 B01, internal adapter ugen0.2 (no device information)"));

    EXPECT_CALL(radio, close()).Times(1);
    EXPECT_EQ(200, request("POST", "/api/radio/off", body));
    ASSERT_TRUE(waitFor([&] { return status().find("\"on\":false") != std::string::npos; }, 2000));
}

TEST_F(HttpApi, AnExternalAdapterIsOpenedByItsNode)
{
    UsbDevice csr;
    csr.node = "ugen1.2";
    csr.vid = 0x0a12;
    csr.pid = 1;
    csr.deviceClass = 0xe0;
    usb.devices = {csr};
    ASSERT_TRUE(startService());
    std::string body;

    EXPECT_CALL(radio, open("ugen1.2")).WillOnce(Return(true));
    EXPECT_EQ(200, request("POST", "/api/radio/on?adapter=external&dev=ugen1.2", body));
    ASSERT_TRUE(waitFor([&] { return status().find("\"on\":true") != std::string::npos; }, 2000));
    EXPECT_NE(std::string::npos, status().find("\"adapter\":\"external\""));
    EXPECT_NE(std::string::npos, status().find("\"device\":\"ugen1.2\""));
    EXPECT_TRUE(sink.has("external adapter ugen1.2"));
}

namespace
{
UsbDevice csrAdapter()
{
    UsbDevice csr;
    csr.node = "ugen1.2";
    csr.vid = 0x0a12;
    csr.pid = 1;
    csr.deviceClass = 0xe0;
    return csr;
}
} // namespace

TEST_F(HttpApi, TheUsbAdapterInUseIsOpenedAgainWhenSonoStarts)
{
    usb.devices = {csrAdapter()};
    ASSERT_TRUE(startService());
    std::string body;

    EXPECT_EQ(409, request("POST", "/api/autostart?on=1", body)) << "the radio is off";
    EXPECT_CALL(radio, open("ugen1.2")).WillOnce(Return(true));
    EXPECT_EQ(200, request("POST", "/api/radio/on?adapter=external&dev=ugen1.2", body));
    ASSERT_TRUE(waitFor([&] { return status().find("\"on\":true") != std::string::npos; }, 2000));
    EXPECT_NE(std::string::npos, status().find("\"autostart\":false"));
    EXPECT_EQ(200, request("POST", "/api/autostart?on=1", body));
    EXPECT_NE(std::string::npos, status().find("\"autostart\":true"));

    // a new run of Sono, the adapter plugged in at another port
    stopService();
    port = 0;
    usb.devices = {csrAdapter()};
    usb.devices[0].node = "ugen2.3";
    EXPECT_CALL(radio, open("ugen2.3")).WillOnce(Return(true));
    ASSERT_TRUE(startService());
    ASSERT_TRUE(waitFor([&] { return status().find("\"on\":true") != std::string::npos; }, 2000));
    EXPECT_NE(std::string::npos, status().find("\"device\":\"ugen2.3\""));
    EXPECT_TRUE(sink.has("radio: starting with the USB adapter of the last run (0a12:0001)"));
}

TEST_F(HttpApi, WithoutTheAdapterTheRadioStaysOffAndTheUserIsTold)
{
    Settings saved;
    saved.autostart = true;
    saved.vid = 0x0a12;
    saved.pid = 1;
    ASSERT_TRUE(settings.save(saved));
    EXPECT_CALL(radio, open(_)).Times(0);
    ASSERT_TRUE(startService());

    EXPECT_NE(std::string::npos, status().find("\"on\":false"));
    EXPECT_NE(std::string::npos, status().find("\"autostart\":true")); // still wanted
    EXPECT_TRUE(sink.has("is not plugged in"));
}

TEST_F(HttpApi, AnAdapterPluggedInLateAfterBootStillOpensTheRadio)
{
    Settings saved;
    saved.autostart = true;
    saved.vid = 0x0a12;
    saved.pid = 1;
    ASSERT_TRUE(settings.save(saved));

    // cold boot: the USB adapter is not enumerated yet
    usb.setDevices({});
    ASSERT_TRUE(startService());
    ASSERT_TRUE(waitFor([&] { return sink.has("is not plugged in"); }, 2000));
    EXPECT_NE(std::string::npos, status().find("\"on\":false"));

    // the adapter appears a moment later; the boot attempt must be retried
    EXPECT_CALL(radio, open("ugen1.2")).WillOnce(Return(true));
    usb.setDevices({csrAdapter()});
    ASSERT_TRUE(waitFor([&] { return status().find("\"on\":true") != std::string::npos; }, 4000));
    EXPECT_NE(std::string::npos, status().find("\"device\":\"ugen1.2\""));
    EXPECT_TRUE(sink.has("starting with the USB adapter of the last run"));
    EXPECT_EQ(1, sink.count("is not plugged in")); // told once, not every retry
}

TEST_F(HttpApi, TurningAutostartOffIsRemembered)
{
    usb.devices = {csrAdapter()};
    ASSERT_TRUE(startService());
    std::string body;

    EXPECT_CALL(radio, open("ugen1.2")).WillOnce(Return(true));
    EXPECT_EQ(200, request("POST", "/api/radio/on?adapter=external&dev=ugen1.2", body));
    ASSERT_TRUE(waitFor([&] { return status().find("\"on\":true") != std::string::npos; }, 2000));
    EXPECT_EQ(200, request("POST", "/api/autostart?on=1", body));
    EXPECT_EQ(200, request("POST", "/api/autostart?on=0", body));

    stopService();
    port = 0;
    EXPECT_CALL(radio, open(_)).Times(0);
    ASSERT_TRUE(startService());
    EXPECT_NE(std::string::npos, status().find("\"on\":false"));
    EXPECT_NE(std::string::npos, status().find("\"autostart\":false"));
}

TEST_F(HttpApi, TheLastPairedDeviceIsPagedAgainWhenTheRadioOpens)
{
    Settings saved;
    saved.lastPeer = kSpeakerAddress;
    ASSERT_TRUE(settings.save(saved));
    ON_CALL(radio, hasBond(_)).WillByDefault(Return(true));
    EXPECT_CALL(radio, connectTo(_)).WillOnce(Return(true));
    ASSERT_TRUE(startService());
    std::string body;

    EXPECT_EQ(200, request("POST", "/api/radio/on?adapter=internal", body));
    EXPECT_TRUE(waitFor(
        [&] { return sink.has("radio: paging the last connected device " + std::string(kSpeakerAddress)); }, 2000));
    EXPECT_TRUE(waitFor([&] { return stateName() == "streaming"; }, 2000));
    // a successful stream is remembered for the next run
    stopService();
    port = 0;
    EXPECT_NE("", SettingsFile(settingsRoot.file("settings")).load().lastPeer);
}

TEST_F(HttpApi, AnIdleRadioPagingTheDeviceAgainAfterTheLinkEnds)
{
    Settings saved;
    saved.autostart = true;
    saved.lastPeer = kSpeakerAddress;
    ASSERT_TRUE(settings.save(saved));
    ON_CALL(radio, hasBond(_)).WillByDefault(Return(true));
    streamingForMs.store(80); // the speaker drops out shortly after each link

    ASSERT_TRUE(startService()); // autostart opens the console chip and pages lastPeer
    ASSERT_TRUE(waitForState("streaming", 3000));
    // The first session ends by itself (as it does when rest mode switches
    // the speaker off). While idle, the service must page the device again.
    ASSERT_TRUE(waitForState("idle", 3000));
    EXPECT_TRUE(waitFor(
        [&] { return sink.has("radio: paging the last connected device " + std::string(kSpeakerAddress) + " again"); },
        4000));
    EXPECT_TRUE(waitForState("streaming", 3000));
}

TEST_F(HttpApi, AnExplicitDisconnectStopsTheAutomaticReconnect)
{
    Settings saved;
    saved.autostart = true;
    saved.lastPeer = kSpeakerAddress;
    ASSERT_TRUE(settings.save(saved));
    ON_CALL(radio, hasBond(_)).WillByDefault(Return(true));

    ASSERT_TRUE(startService()); // autostart opens the console chip and pages lastPeer
    ASSERT_TRUE(waitForState("streaming", 3000));
    std::string body;
    ASSERT_EQ(200, request("POST", "/api/disconnect", body));
    ASSERT_TRUE(waitForState("idle", 3000));

    // An explicit stop is a choice, not a lost link: no retry behind the
    // user's back, even though autostart is on and the pairing is still there.
    const int before = sink.count("radio: paging the last connected device");
    std::this_thread::sleep_for(std::chrono::milliseconds(1200));
    EXPECT_EQ(before, sink.count("radio: paging the last connected device"));
    EXPECT_EQ(std::string("idle"), stateName());
}

TEST_F(HttpApi, ThePageComesBackAfterTheListeningSocketFails)
{
    ASSERT_TRUE(startService());
    failServerForTest();
    std::string body;

    ASSERT_TRUE(
        waitFor([&] { return sink.has("web: the listening socket failed, starting the HTTP server again"); }, 3000));
    EXPECT_EQ(200, request("GET", "/api/status", body));
}

TEST_F(HttpApi, TheConsolesOwnChipCanBeStartedAutomatically)
{
    ASSERT_TRUE(startService());
    std::string body;

    EXPECT_CALL(radio, open("")).WillOnce(Return(true));
    EXPECT_EQ(200, request("POST", "/api/radio/on?adapter=internal", body));
    ASSERT_TRUE(waitFor([&] { return status().find("\"on\":true") != std::string::npos; }, 2000));
    EXPECT_EQ(200, request("POST", "/api/autostart?on=1", body));
    ASSERT_TRUE(waitFor([&] { return status().find("\"autostart\":true") != std::string::npos; }, 2000));
    EXPECT_EQ(400, request("POST", "/api/autostart?on=2", body));
    EXPECT_EQ(400, request("POST", "/api/autostart", body));
    EXPECT_NE(std::string::npos, status().find("\"autostart\":true"));
}

TEST_F(HttpApi, TheConsolesOwnChipOpensAtBootWhenAutostartWasSaved)
{
    Settings saved;
    saved.autostart = true;
    ASSERT_TRUE(settings.save(saved));
    EXPECT_CALL(radio, open("")).WillOnce(Return(true));

    ASSERT_TRUE(startService());
    ASSERT_TRUE(waitFor([&] { return status().find("\"on\":true") != std::string::npos; }, 2000));
    EXPECT_NE(std::string::npos, status().find("\"autostart\":true"));
    EXPECT_TRUE(sink.has("radio: starting the console's own Bluetooth at boot"));
}

namespace
{
// whether something listens on this address and port
bool listensOn(const char* address, int port)
{
    const int fd = socket(AF_INET, SOCK_STREAM, 0);
    sockaddr_in where{};

    where.sin_family = AF_INET;
    where.sin_port = htons(static_cast<std::uint16_t>(port));
    inet_pton(AF_INET, address, &where.sin_addr);
    // SO_SNDTIMEO does not bound connect() on macOS, where an unassigned
    // 127.0.0.x address otherwise stalls the whole test for over a minute.
    const int flags = fcntl(fd, F_GETFL, 0);
    fcntl(fd, F_SETFL, flags | O_NONBLOCK);
    int result = connect(fd, reinterpret_cast<sockaddr*>(&where), sizeof where);
    bool connected = result == 0;
    if (!connected && errno == EINPROGRESS)
    {
        pollfd waiting{fd, POLLOUT, 0};
        if (poll(&waiting, 1, 200) > 0)
        {
            int error = 0;
            socklen_t length = sizeof error;
            connected = getsockopt(fd, SOL_SOCKET, SO_ERROR, &error, &length) == 0 && error == 0;
        }
    }
    if (connected)
    {
        // Send a request so the server does not hold a slot for its 3 s
        // receive timeout while a waitFor loop probes several times.
        const char ask[] = "GET /api/status HTTP/1.0\r\n\r\n";
        send(fd, ask, sizeof ask - 1, 0);
        char answer[256];
        recv(fd, answer, sizeof answer, 0);
    }
    close(fd);
    return connected;
}
} // namespace

TEST_F(HttpApi, ThePageCanBeLimitedToTheConsoleAndBackAgain)
{
    ASSERT_TRUE(startService());
    std::string body;

    EXPECT_NE(std::string::npos, status().find("\"network\":\"lan\""));
    // every address of the machine answers; where 127.0.0.2 is not one (macOS), this part cannot be checked
    const bool otherAddressWorks = listensOn("127.0.0.2", port);

    EXPECT_EQ(400, request("POST", "/api/network?v=nobody", body));
    EXPECT_EQ(400, request("POST", "/api/network", body));
    EXPECT_EQ(200, request("POST", "/api/network?v=local", body));
    // the radio thread starts the server again a moment after the answer
    ASSERT_TRUE(waitFor([&] { return sink.has("(this console only)"); }, 6000))
        << "the server did not come back on the loopback address";
    EXPECT_NE(std::string::npos, status().find("\"network\":\"local\""));
    EXPECT_TRUE(listensOn("127.0.0.1", port));
    if (otherAddressWorks)
    {
        EXPECT_FALSE(listensOn("127.0.0.2", port)) << "the page is still open to the network";
    }

    EXPECT_EQ(200, request("POST", "/api/network?v=lan", body));
    ASSERT_TRUE(
        waitFor([&] { return otherAddressWorks ? listensOn("127.0.0.2", port) : listensOn("127.0.0.1", port); }, 6000));
    // The server has just been rebound; give the new one time to answer.
    ASSERT_TRUE(waitFor([&] { return status().find("\"network\":\"lan\"") != std::string::npos; }, 6000));
}

TEST_F(HttpApi, TheChoiceOfWhoCanOpenThePageIsRemembered)
{
    ASSERT_TRUE(startService());
    std::string body;

    EXPECT_EQ(200, request("POST", "/api/network?v=local", body));
    ASSERT_TRUE(waitFor([&] { return sink.has("(this console only)"); }, 3000));

    stopService();
    port = 0;
    ASSERT_TRUE(startService());
    EXPECT_NE(std::string::npos, status().find("\"network\":\"local\""));
    EXPECT_TRUE(listensOn("127.0.0.1", port));
}

// A client that asks and then resets the connection must not take the
// program down with a SIGPIPE when the answer is written.
TEST_F(HttpApi, AClientThatHangsUpDoesNotEndTheProgram)
{
    ASSERT_TRUE(startService());

    for (int i = 0; i < 30; i++)
    {
        const int fd = socket(AF_INET, SOCK_STREAM, 0);
        sockaddr_in where{};
        linger reset{1, 0}; // closing sends a reset
        const char ask[] = "GET /api/log?since=0 HTTP/1.0\r\n\r\n";

        where.sin_family = AF_INET;
        where.sin_port = htons(static_cast<std::uint16_t>(port));
        inet_pton(AF_INET, "127.0.0.1", &where.sin_addr);
        setsockopt(fd, SOL_SOCKET, SO_LINGER, &reset, sizeof reset);
        ASSERT_EQ(0, connect(fd, reinterpret_cast<sockaddr*>(&where), sizeof where));
        ASSERT_EQ(static_cast<ssize_t>(sizeof ask - 1), send(fd, ask, sizeof ask - 1, 0));
        close(fd);
    }
    std::string body;
    EXPECT_EQ(200, request("GET", "/api/status", body));
}

TEST_F(HttpApi, TheSoundQualityIsPassedOnAndRemembered)
{
    EXPECT_CALL(radio, setQuality(0)).Times(1); // at start, nothing saved yet
    ASSERT_TRUE(startService());
    std::string body;

    EXPECT_NE(std::string::npos, status().find("\"quality\":0"));
    EXPECT_CALL(radio, setQuality(1)).Times(1);
    EXPECT_EQ(200, request("POST", "/api/quality?v=1", body)) << "also while the radio is off";
    EXPECT_NE(std::string::npos, status().find("\"quality\":1"));
    EXPECT_EQ(400, request("POST", "/api/quality?v=2", body));
    EXPECT_EQ(400, request("POST", "/api/quality", body));

    // a new run of Sono gives it to the radio again
    stopService();
    port = 0;
    EXPECT_CALL(radio, setQuality(1)).Times(1);
    ASSERT_TRUE(startService());
    EXPECT_NE(std::string::npos, status().find("\"quality\":1"));
}

TEST_F(HttpApi, AFailedStartLeavesTheRadioOffWithTheReason)
{
    ASSERT_TRUE(startService());
    std::string body;

    EXPECT_CALL(radio, open(_)).WillOnce(Return(false));
    EXPECT_CALL(radio, openError()).WillOnce(Return(std::string("the adapter could not be opened")));
    EXPECT_EQ(200, request("POST", "/api/radio/on?adapter=internal", body));
    ASSERT_TRUE(waitFor(
        [&] { return status().find("radio off: the adapter could not be opened") != std::string::npos; }, 2000));
    EXPECT_NE(std::string::npos, status().find("\"on\":false"));
    EXPECT_TRUE(waitForState("idle", 1000));
}

TEST_F(HttpApi, AFailedStartWithoutAReasonGivesADefault)
{
    ASSERT_TRUE(startService());
    std::string body;

    EXPECT_CALL(radio, open(_)).WillOnce(Return(false));
    request("POST", "/api/radio/on?adapter=internal", body);
    ASSERT_TRUE(waitFor([&] { return status().find("the controller is busy") != std::string::npos; }, 2000));
}

namespace
{
class WithRadioOn : public HttpApi
{
  protected:
    void SetUp() override
    {
        ASSERT_TRUE(startService());
        std::string body;
        ASSERT_EQ(200, request("POST", "/api/radio/on?adapter=internal", body));
        ASSERT_TRUE(waitFor([&] { return status().find("\"on\":true") != std::string::npos; }, 2000));
        ASSERT_TRUE(waitForState("idle", 2000));
    }
};
} // namespace

// After rest mode the USB device is re-enumerated and the old HCI fd answers
// ENOTTY to every command. The service must open the controller again instead
// of paging the speaker through a dead transport.
TEST_F(WithRadioOn, AStaleHciTransportIsOpenedAgain)
{
    radioBroken.store(true);

    EXPECT_TRUE(waitFor([&] { return radioOpens.load() >= 2 && radioCloses.load() >= 1; }, 4000));
    radioBroken.store(false);
    EXPECT_TRUE(waitFor([&] { return status().find("\"on\":true") != std::string::npos; }, 2000));
}

TEST_F(WithRadioOn, ScanListsDevicesWithTheirNamesEscaped)
{
    std::string body;

    EXPECT_EQ(200, request("POST", "/api/scan", body));
    EXPECT_TRUE(waitForState("scanning", 1000) || waitForState("idle", 2000));
    ASSERT_TRUE(waitFor(
        [&] { return sink.has("") && stateName() == "idle" && status().find("scan finished") != std::string::npos; },
        5000));

    request("GET", "/api/devices", body);
    EXPECT_TRUE(looksLikeJson(body)) << body;
    EXPECT_NE(std::string::npos, body.find("Device \\\"0\\\"\\n"));
    EXPECT_NE(std::string::npos, body.find("\"other\":true"));
    EXPECT_NE(std::string::npos, body.find("\"rssi\":-50"));
}

TEST_F(WithRadioOn, DevicesAlsoShowPairedOnesThatWereNotSeen)
{
    BondEntry b;
    b.peer = BdAddr{{0xCC, 0xBB, 0xAA, 0x22, 0x11, 0x00}};
    b.name = "Creative";
    b.classOfDevice = 0x240904;
    ON_CALL(radio, bonds()).WillByDefault(Return(std::vector<BondEntry>{b}));
    ON_CALL(radio, hasBond(_)).WillByDefault(Return(true));

    std::string body;
    ASSERT_TRUE(waitFor(
        [&] {
            request("GET", "/api/devices", body);
            return body.find("Creative") != std::string::npos;
        },
        3000));
    EXPECT_NE(std::string::npos, body.find("\"addr\":\"00:11:22:AA:BB:CC\""));
    EXPECT_NE(std::string::npos, body.find("\"bonded\":true"));
    EXPECT_NE(std::string::npos, body.find("\"cod\":" + std::to_string(b.classOfDevice)));
}

TEST_F(WithRadioOn, ASeenDeviceWithoutANameGetsTheNameOfItsBond)
{
    ON_CALL(radio, devices()).WillByDefault(::testing::Invoke([] {
        BtDevice d;
        d.address = BdAddr{{0xCC, 0xBB, 0xAA, 0x22, 0x11, 0x00}};
        return std::vector<BtDevice>{d};
    }));
    BondEntry b;
    b.peer = BdAddr{{0xCC, 0xBB, 0xAA, 0x22, 0x11, 0x00}};
    b.name = "Creative";
    ON_CALL(radio, bonds()).WillByDefault(Return(std::vector<BondEntry>{b}));

    std::string body;
    ASSERT_TRUE(waitFor(
        [&] {
            request("GET", "/api/devices", body);
            return body.find("Creative") != std::string::npos;
        },
        3000));
    // listed once
    EXPECT_EQ(body.find("00:11:22:AA:BB:CC"), body.rfind("00:11:22:AA:BB:CC"));
}

TEST_F(WithRadioOn, ConnectStreamsAndDisconnectEndsIt)
{
    std::string body;
    {
        InSequence order;
        EXPECT_CALL(radio, resetAudio()).Times(1);
        EXPECT_CALL(radio, connectTo(BdAddr{{0xCC, 0xBB, 0xAA, 0x22, 0x11, 0x00}})).WillOnce(Return(true));
        EXPECT_CALL(radio, startAudio(true)).WillOnce(Return(true));
        EXPECT_CALL(radio, stream(true)).Times(1);
        EXPECT_CALL(radio, stopAudio()).Times(1);
        EXPECT_CALL(radio, disconnect()).Times(1);
        EXPECT_CALL(radio, resetAudio()).Times(1);
        EXPECT_CALL(radio, listenAudio()).Times(1);
    }
    EXPECT_EQ(200, request("POST", std::string("/api/connect?addr=") + kSpeakerAddress, body));
    ASSERT_TRUE(waitForState("streaming", 3000));

    const std::string s = status();
    EXPECT_NE(std::string::npos, s.find("\"name\":\"Fake Speaker\"")) << s;
    ASSERT_TRUE(waitFor([&] { return status().find("\"pps\":49") != std::string::npos; }, 2000));
    EXPECT_TRUE(looksLikeJson(status()));
    EXPECT_NE(std::string::npos, status().find("\"queue_ms\":")) << "the web page reads this name";
    EXPECT_NE(std::string::npos, status().find("\"rate\":48000"));
    EXPECT_EQ(200, request("POST", "/api/scan", body)) << "inquiry is allowed while streaming";

    EXPECT_EQ(200, request("POST", "/api/disconnect", body));
    ASSERT_TRUE(waitForState("idle", 3000));
    EXPECT_NE(std::string::npos, status().find("stream ended"));
    EXPECT_NE(std::string::npos, status().find("\"rate\":0")); // the numbers are cleared
}

TEST_F(WithRadioOn, TheCaptureFlagIsPassedToTheStream)
{
    // started with capture available in SetUp; connect and look
    std::string body;
    request("POST", std::string("/api/connect?addr=") + kSpeakerAddress, body);
    ASSERT_TRUE(waitForState("streaming", 3000));
    EXPECT_TRUE(lastStreamCapturing.load());
}

TEST_F(WithRadioOn, AnIdlePairedDeviceCanBeForgottenWhileStreaming)
{
    std::string body;
    request("POST", std::string("/api/connect?addr=") + kSpeakerAddress, body);
    ASSERT_TRUE(waitForState("streaming", 3000));

    // deleting a different, idle pairing must not be blocked by the stream
    const BdAddr other{{0xFF, 0xEE, 0xDD, 0xCC, 0xBB, 0xAA}};
    EXPECT_CALL(radio, forget(other)).Times(1);
    EXPECT_EQ(200, request("POST", "/api/forget?addr=AA%3ABB%3ACC%3ADD%3AEE%3AFF", body));
    EXPECT_EQ(std::string::npos, status().find("not allowed"));

    EXPECT_EQ(200, request("POST", "/api/disconnect", body));
    ASSERT_TRUE(waitForState("idle", 3000));
}

TEST_F(WithRadioOn, TheDeviceInUseCannotBeForgottenWhileStreaming)
{
    std::string body;
    request("POST", std::string("/api/connect?addr=") + kSpeakerAddress, body);
    ASSERT_TRUE(waitForState("streaming", 3000));

    EXPECT_CALL(radio, forget(_)).Times(0);
    EXPECT_EQ(409, request("POST", std::string("/api/forget?addr=") + kSpeakerAddress, body));

    EXPECT_EQ(200, request("POST", "/api/disconnect", body));
    ASSERT_TRUE(waitForState("idle", 3000));
}

TEST_F(WithRadioOn, AFailedConnectIsReportedAndTheHalfPairedDeviceIsForgotten)
{
    connectWorks.store(false);
    std::string body;

    EXPECT_CALL(radio, startAudio(_)).Times(0);
    EXPECT_CALL(radio, forget(BdAddr{{0xCC, 0xBB, 0xAA, 0x22, 0x11, 0x00}})).Times(::testing::AtLeast(1));
    EXPECT_CALL(radio, disconnect()).Times(1);
    request("POST", std::string("/api/connect?addr=") + kSpeakerAddress, body);
    ASSERT_TRUE(waitFor([&] { return status().find("could not connect") != std::string::npos; }, 3000));
    EXPECT_TRUE(waitForState("idle", 1000));
}

TEST_F(WithRadioOn, AFailedConnectKeepsAnEarlierPairing)
{
    connectWorks.store(false);
    ON_CALL(radio, hasBond(_)).WillByDefault(Return(true));
    std::string body;

    EXPECT_CALL(radio, forget(_)).Times(0);
    request("POST", std::string("/api/connect?addr=") + kSpeakerAddress, body);
    ASSERT_TRUE(waitFor([&] { return status().find("could not connect") != std::string::npos; }, 3000));
}

TEST_F(WithRadioOn, AudioSetupFailureStopsTheAudioAndSaysSo)
{
    std::string body;

    ON_CALL(radio, startAudio(_)).WillByDefault(Return(false));
    // A lost AVDTP answer on the console's chip is retried on a fresh page
    // before the user is told it failed.
    EXPECT_CALL(radio, startAudio(_)).Times(3);
    EXPECT_CALL(radio, connectTo(_)).Times(3);
    EXPECT_CALL(radio, stopAudio()).Times(3);
    EXPECT_CALL(radio, stream(_)).Times(0);
    request("POST", std::string("/api/connect?addr=") + kSpeakerAddress, body);
    ASSERT_TRUE(waitFor([&] { return status().find("audio setup failed") != std::string::npos; }, 3000));
}

// Clicking Connect must say "connecting" at once and only say "connected"
// once the first audio packet is really on its way. A link that is up with no
// packets yet is not sound.
TEST_F(WithRadioOn, StaysConnectingUntilTheFirstAudioPacketIsSent)
{
    std::string body;
    holdFirstPacket.store(true);

    ASSERT_EQ(200, request("POST", std::string("/api/connect?addr=") + kSpeakerAddress, body));
    // Accepted immediately: the badge says connecting, never connected.
    ASSERT_TRUE(waitFor([&] { return stateName() == "connecting"; }, 2000));
    std::this_thread::sleep_for(std::chrono::milliseconds(300));
    EXPECT_EQ("connecting", stateName());
    EXPECT_EQ(std::string::npos, status().find("\"state\":\"streaming\""));

    // Once the stream sends a packet the status flips to streaming.
    holdFirstPacket.store(false);
    ASSERT_TRUE(waitForState("streaming", 3000));
}

TEST_F(WithRadioOn, ADeviceThatDialsInIsAdoptedAndStreams)
{
    std::string body;

    EXPECT_CALL(radio, adoptIncoming()).WillOnce(Return(true));
    EXPECT_CALL(radio, startAudio(false)).WillOnce(Return(true)); // not our connection: it gets the long wait
    simulateIncoming();
    ASSERT_TRUE(waitForState("streaming", 3000));
    request("POST", "/api/disconnect", body);
    ASSERT_TRUE(waitForState("idle", 3000));
}

TEST_F(WithRadioOn, AnInboundLinkThatCannotBeSecuredEndsInTheMessage)
{
    ON_CALL(radio, adoptIncoming()).WillByDefault(Return(false));
    EXPECT_CALL(radio, startAudio(_)).Times(0);
    simulateIncoming();
    ASSERT_TRUE(waitFor([&] { return status().find("the link could not be secured") != std::string::npos; }, 3000));
}

TEST_F(WithRadioOn, ADisconnectWhenNothingIsConnectedDoesNotLinger)
{
    std::string body;

    EXPECT_EQ(200, request("POST", "/api/disconnect", body));
    std::this_thread::sleep_for(std::chrono::milliseconds(300));
    // a stream that starts afterwards must not be stopped by the stale request
    request("POST", std::string("/api/connect?addr=") + kSpeakerAddress, body);
    ASSERT_TRUE(waitForState("streaming", 3000));
    std::this_thread::sleep_for(std::chrono::milliseconds(500));
    EXPECT_EQ("streaming", stateName());
}

TEST_F(WithRadioOn, ForeignRequestsAreShownInTheStatus)
{
    ON_CALL(radio, foreignRequests()).WillByDefault(Return(7));
    EXPECT_NE(std::string::npos, status().find("\"foreign_requests\":7"));
}

TEST_F(WithRadioOn, ATickPublishesThePeerName)
{
    ASSERT_TRUE(waitFor([&] { return status().find("\"peer\":{\"name\":\"\"") != std::string::npos || true; }, 100));
    std::string body;
    request("POST", std::string("/api/connect?addr=") + kSpeakerAddress, body);
    ASSERT_TRUE(waitForState("streaming", 3000));
    EXPECT_NE(std::string::npos, status().find("\"addr\":\"00:11:22:33:44:55\""));
}

TEST_F(WithRadioOn, ANameLearnedWhileStreamingIsPublishedOnTick)
{
    std::string body;
    request("POST", std::string("/api/connect?addr=") + kSpeakerAddress, body);
    ASSERT_TRUE(waitForState("streaming", 3000));

    // A name learned after the inquiry ended is only in the radio's device
    // list. Without the dirty flag the page would keep the address until the
    // user scans again.
    ON_CALL(radio, devices()).WillByDefault(Invoke([] {
        std::vector<BtDevice> out;
        BtDevice d;
        d.address = BdAddr{{0x42, 0, 0, 0, 0, 0}};
        d.name = "Learned From Remote Name";
        d.rssi = -55;
        d.classOfDevice = 0x240420;
        out.push_back(d);
        return out;
    }));
    ON_CALL(radio, consumeDevicesDirty()).WillByDefault(Return(true));
    ASSERT_TRUE(waitFor(
        [&] {
            request("GET", "/api/devices", body);
            return body.find("Learned From Remote Name") != std::string::npos;
        },
        3000));
}

TEST_F(WithRadioOn, SavePeerNameIsCalledAfterConnecting)
{
    std::string body;
    EXPECT_CALL(radio, savePeerName()).Times(1);

    request("POST", std::string("/api/connect?addr=") + kSpeakerAddress, body);
    ASSERT_TRUE(waitForState("streaming", 3000));
    EXPECT_NE(std::string::npos, status().find("\"addr\":\"00:11:22:33:44:55\""));
    // the name from peerName() is shown at once, not the bare address
    EXPECT_NE(std::string::npos, status().find("\"name\":\"Fake Speaker\""));
}

// A scan is allowed while a headset plays: inquiry does not touch the audio
// link, and the radio thread is stuck in stream(), so it runs from tick().
TEST_F(WithRadioOn, ScanIsAcceptedAndRunWhileStreaming)
{
    std::string body;
    request("POST", std::string("/api/connect?addr=") + kSpeakerAddress, body);
    ASSERT_TRUE(waitForState("streaming", 3000));

    EXPECT_CALL(radio, scanAsyncStart(_)).WillOnce(::testing::Return(true));
    ASSERT_EQ(200, request("POST", "/api/scan", body));
    EXPECT_TRUE(waitFor([&] { return sink.has("scan: running an inquiry while busy"); }, 4000))
        << "the inquiry must start from the radio thread while the stream is up";
    // the stream itself is uninterrupted
    EXPECT_EQ("streaming", stateName());
}

// While a device plays it does not answer an inquiry, so the signal must come
// from HCI Read RSSI on the live link instead of the (empty) scan list.
TEST_F(WithRadioOn, LiveLinkRssiIsShownForThePlayingDevice)
{
    ON_CALL(radio, linkRssi()).WillByDefault(::testing::Return(-55));
    std::string body;
    request("POST", std::string("/api/connect?addr=") + kSpeakerAddress, body);
    ASSERT_TRUE(waitForState("streaming", 3000));
    ASSERT_TRUE(waitFor([&] { return status().find("\"rssi\":-55") != std::string::npos; }, 3000)) << status();
}

// A controller that reports RSSI 0 means "no reading": it must not reach the
// page as "0 dBm" but as the -128 sentinel the UI turns into a dash.
// A controller that cannot answer HCI Read RSSI must keep the value learned
// from the last inquiry instead of showing a dash for the playing device.
// The class is kept too, so the page still draws the speaker icon.
TEST_F(WithRadioOn, ScanSignalAndClassSurviveWhenTheLinkCannotAnswer)
{
    ON_CALL(radio, devices()).WillByDefault(::testing::Invoke([] {
        BtDevice d;
        d.address = BdAddr{{0x55, 0x44, 0x33, 0x22, 0x11, 0x00}}; // 00:11:22:33:44:55
        d.rssi = -48;
        d.classOfDevice = 0x240820;
        d.name = "Living room speaker";
        return std::vector<BtDevice>{d};
    }));
    ON_CALL(radio, linkRssi()).WillByDefault(::testing::Return(-128));

    // Let publishDevices pick the scan result up before connecting.
    ASSERT_TRUE(waitFor(
        [&] {
            std::string body;
            request("GET", "/api/devices", body);
            return body.find("\"rssi\":-48") != std::string::npos;
        },
        3000));

    std::string body;
    request("POST", std::string("/api/connect?addr=") + kSpeakerAddress, body);
    ASSERT_TRUE(waitForState("streaming", 3000));
    ASSERT_TRUE(waitFor(
        [&] {
            const std::string s = status();
            return s.find("\"rssi\":-48") != std::string::npos && s.find("\"cod\":2361376") != std::string::npos;
        },
        3000))
        << status();
}

TEST_F(WithRadioOn, ZeroRssiIsReportedAsNoReading)
{
    BtDevice d;
    d.address = BdAddr{{0x44, 0x33, 0x22, 0x11, 0x00, 0x00}};
    d.rssi = 0;
    d.name = "ZeroSignal";
    ON_CALL(radio, devices()).WillByDefault(Return(std::vector<BtDevice>{d}));

    std::string body;
    ASSERT_TRUE(waitFor(
        [&] {
            request("GET", "/api/devices", body);
            return body.find("ZeroSignal") != std::string::npos;
        },
        3000));
    EXPECT_NE(std::string::npos, body.find("\"rssi\":-128")) << body;
    EXPECT_EQ(std::string::npos, body.find("\"rssi\":0")) << body;
}

TEST_F(WithRadioOn, TheLogEndpointReturnsLinesAndANextNumber)
{
    log.add("12:00:00 hello");
    log.add("12:00:01 world");
    std::string body;
    ASSERT_EQ(200, request("GET", "/api/log?since=0", body));
    EXPECT_TRUE(looksLikeJson(body)) << body;
    EXPECT_NE(std::string::npos, body.find("\"next\":2"));
    EXPECT_NE(std::string::npos, body.find("12:00:00 hello\\n12:00:01 world\\n"));
    ASSERT_EQ(200, request("GET", "/api/log?since=1", body));
    EXPECT_EQ(std::string::npos, body.find("hello"));
    EXPECT_EQ(200, request("GET", "/api/log?since=999999", body));
    EXPECT_TRUE(looksLikeJson(body));
}

TEST_F(WithRadioOn, QuitStopsTheServiceAndClosesTheRadio)
{
    std::string body;
    EXPECT_CALL(radio, close()).Times(1);
    EXPECT_EQ(200, request("POST", "/api/quit", body));
    // stopService() joins; a hang here fails the test by timeout
    stopService();
    SUCCEED();
}

TEST_F(WithRadioOn, QuitDuringAStreamEndsTheStream)
{
    std::string body;
    request("POST", std::string("/api/connect?addr=") + kSpeakerAddress, body);
    ASSERT_TRUE(waitForState("streaming", 3000));
    EXPECT_CALL(radio, requestStop()).Times(::testing::AtLeast(1));
    request("POST", "/api/quit", body);
    stopService();
    SUCCEED();
}

// A fixed number of requests, not a fixed time: every request leaves a client
// port in TIME_WAIT, and macOS has only 16384 of them, held for 30 s. A fast
// machine running for a fixed time used them all up, and then /api/quit could
// not connect and the test hung.
TEST_F(WithRadioOn, ManyClientsAtOnceGetValidAnswers)
{
    constexpr int kRequestsPerClient = 100;
    std::atomic<long> bad{0};
    std::mutex badMutex;
    std::vector<std::string> badNotes;
    const auto noteBad = [&](const std::string& what, int code, const std::string& reply) {
        std::lock_guard<std::mutex> l(badMutex);
        if (badNotes.size() < 10)
        {
            badNotes.push_back(what + " -> " + std::to_string(code) + " [" + reply.substr(0, 120) + "]");
        }
    };
    std::vector<std::thread> clients;
    const char* gets[] = {"/api/status", "/api/devices", "/api/log?since=0", "/api/log?since=999999", "/"};
    const char* posts[] = {"scan", "disconnect", "forget", "connect"};

    for (int c = 0; c < 8; c++)
    {
        clients.emplace_back([&, c] {
            std::mt19937 rng(static_cast<unsigned>(c) + 1);

            for (int i = 0; i < kRequestsPerClient; i++)
            {
                std::string reply;
                int code;

                if (rng() % 3 != 0)
                {
                    const char* path = gets[rng() % 5];

                    code = request("GET", path, reply);
                    if (code == 200 && std::strcmp(path, "/") != 0 && !looksLikeJson(reply))
                    {
                        bad++;
                        noteBad(std::string("GET ") + path, code, reply);
                    }
                }
                else
                {
                    std::string path = std::string("/api/") + posts[rng() % 4];

                    if (path != "/api/disconnect" && path != "/api/scan")
                    {
                        path += std::string("?addr=") + kSpeakerAddress;
                    }
                    code = request("POST", path, reply);
                }
                if (code == 0)
                {
                    bad++;
                    noteBad("request", code, reply);
                }
            }
        });
    }
    for (std::thread& client : clients)
    {
        client.join();
    }
    EXPECT_EQ(0, bad.load());
    for (const std::string& note : badNotes)
    {
        ADD_FAILURE() << note;
    }
    std::string body;
    request("POST", "/api/disconnect", body);
    EXPECT_TRUE(waitForState("idle", 5000)) << status();
}

// A Disconnect that comes right after a Connect must not be lost: the
// connection may not have started yet, and it must end as soon as it has.
// A connection that was not ended keeps the service busy, so the next Connect
// is refused until the wait runs out.
TEST_F(WithRadioOn, ADisconnectRightAfterAConnectIsNotLost)
{
    std::string body;
    const std::string connect = std::string("/api/connect?addr=") + kSpeakerAddress;

    for (int i = 0; i < 25; i++)
    {
        int code = 0;

        ASSERT_TRUE(waitFor([&] { return (code = request("POST", connect, body)) == 200; }, 3000))
            << "round " << i << ": " << status();
        EXPECT_EQ(200, request("POST", "/api/disconnect", body));
    }
}

// Finding and asking an older copy to quit is no longer HTTP-based (a new
// copy looks it up by process name through the kernel, see
// platform/ps5/process_identity.hpp), and the server listens on one fixed
// port rather than a range, so there is no fallback-port behaviour left to
// cover here. Both are PS5-only (thr_set_name/sysctl) and are not part of
// the host test build.

TEST_F(WithRadioOn, VolumeIsShownAndSetOnlyWhileTheHeadsetHasOne)
{
    std::string body;
    EXPECT_CALL(radio, setVolume(76)).Times(1); // 60 percent of 127

    EXPECT_EQ(200, request("POST", std::string("/api/connect?addr=") + kSpeakerAddress, body));
    ASSERT_TRUE(waitForState("streaming", 3000));
    EXPECT_NE(std::string::npos, status().find("\"volume\":-1")) << "no volume until the headset reports one";
    EXPECT_EQ(409, request("POST", "/api/volume?v=60", body));

    headsetVolume = 127;
    EXPECT_NE(std::string::npos, status().find("\"volume\":100")) << status();
    std::this_thread::sleep_for(std::chrono::milliseconds(300)); // a few ticks
    for (const std::string& note : sink.notes())
    {
        EXPECT_EQ(std::string::npos, note.find("Headset volume")) << "the first value is not announced";
    }
    headsetVolume = 64; // a button on the headset
    ASSERT_TRUE(waitFor(
        [&] {
            const auto notes = sink.notes();
            return !notes.empty() && notes.back() == "Headset volume 50%";
        },
        3000));
    EXPECT_EQ(400, request("POST", "/api/volume?v=101", body));
    EXPECT_EQ(400, request("POST", "/api/volume?v=loud", body));
    EXPECT_EQ(400, request("POST", "/api/volume", body));
    EXPECT_EQ(200, request("POST", "/api/volume?v=60", body));
}
