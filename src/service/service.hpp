// SPDX-License-Identifier: GPL-3.0-or-later
// The service: a state machine that is driven by commands from the web
// interface and by paired devices dialling in.
//
// The radio is only ever touched by the thread that runs run(). Other
// threads use post() and the *Json() snapshots, which are guarded by
// m_mutex; the two flags that must be seen at once from the radio thread are
// atomic.
#pragma once

#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <map>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include "core/ports/usb_directory.hpp"
#include "core/radio.hpp"
#include "service/home_screen_shortcut.hpp"
#include "service/log_buffer.hpp"
#include "service/settings.hpp"
#include "service/web.hpp"

namespace sono
{

class Service final
{
  public:
    enum class State
    {
        Idle,
        Scanning,
        Connecting,
        Streaming
    };
    // What a command got: Ok = taken; Busy = another command is waiting to be
    // run; BadAddress / BadAdapter = the argument is wrong; NotAllowed = not in
    // this state (or an unknown command); RadioOff = it needs the radio on.
    enum class PostResult
    {
        Ok,
        Busy,
        BadAddress,
        NotAllowed,
        RadioOff,
        BadAdapter,
        BadValue
    };

    // The caller owns `radio`, `usb`, `shortcut`, `settings` and `log` and keeps them alive.
    // `page`: the control page. `model`: the console's model name for the log;
    // may be empty. `address`: where the console can be reached on the network,
    // for the "ready" notification; may be empty. `port`: where the web
    // interface listens.
    Service(IRadio& radio, IUsbDirectory& usb, HomeScreenShortcut& shortcut, SettingsFile& settings, LogBuffer& log,
            std::string_view page, std::string model, std::string address, int port = kDefaultPort);

    // ---- any thread -------------------------------------------------
    // A command from the web interface: scan, connect, forget (the last two with
    // an address), disconnect, uninstall-shortcut or quit. Scan, connect and
    // forget only run while idle and are done later by the radio thread, one at
    // a time; disconnect and quit are always accepted.
    PostResult post(std::string_view command, std::string_view address);
    // Switch the radio on with the chosen controller ("internal", or
    // "external" with the name of its node under /dev) or off again. Until
    // it is on, nothing touches the USB side.
    PostResult startRadio(std::string_view adapter, std::string_view node);
    PostResult stopRadio();
    // The headset's volume as a percentage, 0..100, while streaming to a
    // headset that has a volume control.
    PostResult setVolume(std::string_view percent);
    // Whether the radio is opened with the USB adapter in use when Sono starts
    // ("1" or "0"). Needs the radio on with a USB adapter; the console's own
    // chip is always started by hand.
    PostResult setAutostart(std::string_view on);
    // The sound quality of the next stream, "0" normal or "1" high; saved for
    // the next run too. Always accepted.
    PostResult setQuality(std::string_view quality);
    // Who can open the web page: "lan" (anyone on the network) or "local" (only
    // this console, on its loopback address). Saved for the next run; the
    // server is started again on the radio thread, so the answer to this
    // request is sent first. Always accepted.
    PostResult setNetwork(std::string_view who);
    // The state, the peer, the stream numbers and the radio, as JSON for /api/status.
    std::string statusJson();
    // The last scan plus the paired devices, as JSON for /api/devices.
    std::string devicesJson();
    // The live numbers from the streaming loop (the radio's stream observer).
    void publishStream(int rate, int queueMs, int packetsPerSecond, long packets);

    // Test hook: pretend the listening socket failed, to exercise the
    // recovery path that a network down/up on the console needs.
    void failServerForTest()
    {
        m_server.failForTest();
    }

    // ---- radio thread only ------------------------------------------
    // Starts the web server and serves commands until "quit" is posted, then
    // stops the server and the radio. Returns true. `capturing`: the audio
    // capture is already running.
    bool run(bool capturing);
    // Called about once a second from inside the radio's poll: flushes the log,
    // refreshes the peer and the device list, and ends a session that was asked to stop.
    void tick();

    // the port the web interface listens on (0 until it is up)
    int port() const
    {
        return m_server.port();
    }

  private:
    enum class Command
    {
        None,
        Scan,
        Connect,
        Forget,
        StartRadio,
        StopRadio
    };

    // The one command waiting for the radio thread.
    struct Pending
    {
        Command command = Command::None;
        BdAddr address{};
        std::string node; // StartRadio: empty = the console's chip
    };

    // A device as the page shows it (the text is already final).
    struct DeviceInfo
    {
        std::string address;
        std::string name;
        int rssi = -128;
        unsigned cod = 0;
        bool bonded = false;
        bool connected = false;
        bool other = false; // probably not an audio device
    };

    struct StreamInfo
    {
        int rate = 0;
        int queueMs = 0;
        int packetsPerSecond = 0;
        long packets = 0;
    };

    // Changes the state and the message the page shows.
    void setState(State state, const char* fmt, ...) __attribute__((format(printf, 3, 4)));
    Pending takePending();
    void publishDevices();
    void addBondedDevices(std::vector<DeviceInfo>& devices, const std::map<std::string, DeviceInfo>& known,
                          const std::optional<BdAddr>& current);
    void announceVolume();
    // At start, before the web server: takes the saved settings.
    void loadSettings();
    // At start: opens the radio with the saved USB adapter when asked to.
    // Returns true once the radio is on (or nothing was asked for).
    bool autostartRadio();
    // While the boot-time attempt is still pending, keep retrying for a short
    // window: on a cold boot the USB adapter is often enumerated late.
    void retryAutostart();
    // Starts the web server again when setNetwork() asked for another address.
    void applyNetwork();
    // Restarts the HTTP server when its listening socket failed after the
    // console's network went down and up.
    void restartServerIfFailed();
    // Remembers/forgets the device to page again when the radio opens.
    void rememberLastPeer(const BdAddr& peer);
    void forgetLastPeer(const BdAddr& peer);
    void reconnectLastPeer();
    // While idle, page the last paired device again if autostart is on. A
    // console waking from rest mode and a speaker that powers on later both
    // leave us idle with nothing dialling in, so this keeps trying until the
    // device answers or the user asks for something else.
    void maybeAutoReconnect();
    // One connection from start to end; `address` null = a device dialled in.
    void runSession(bool capturing, const BdAddr* address);
    // Opens the controller (empty node = the console's chip); false, with the
    // reason shown, when it does not start.
    bool openRadio(const std::string& node);
    void closeRadio();
    // Closes a controller whose USB device was re-enumerated by rest mode,
    // finds the adapter again (its /dev node may have changed) and opens it.
    void reopenRadio();

    // the state and the radio flag, for the radio thread
    State currentState();
    bool radioIsOn();

    // the saved choice of who can open the web page
    bool localOnly();

    // true when a newer copy asked us to quit (and now "quit" is posted)
    bool checkQuitSignal();
    // true once, after the console woke from rest mode
    bool checkResumeSignal();

    static const char* stateName(State state);

    IRadio& m_radio;
    IUsbDirectory& m_usb;
    HomeScreenShortcut& m_shortcut;
    SettingsFile& m_settings;
    std::string m_model;
    std::string m_address;

    std::mutex m_mutex;
    State m_state = State::Idle;
    std::string m_message;
    std::string m_peerName;
    std::string m_peerAddress;
    std::vector<DeviceInfo> m_devices;
    StreamInfo m_stream;
    Pending m_pending;
    bool m_radioOn = false;
    std::string m_adapterNode;                        // empty = internal
    std::uint16_t m_adapterVid = 0, m_adapterPid = 0; // of the USB adapter in use
    Settings m_saved;                                 // what the settings file holds

    std::atomic<bool> m_quit{false};          // "quit" was posted
    std::atomic<bool> m_restartServer{false}; // setNetwork() changed the address
    // set by the web threads, honoured by the radio thread
    std::atomic<bool> m_disconnectRequested{false};
    // A scan asked for while a headset plays. Inquiry does not touch the
    // audio link, so the radio thread runs it at the next tick instead of
    // refusing it (the pending queue is not drained during a stream).
    std::atomic<bool> m_scanRequested{false};
    // Remember the previous tick so the final batch of inquiry results is
    // published even after scanAsyncActive() flips back to false.
    bool m_scanWasActive = false;
    // Next moment at which an idle radio may page the last device again.
    std::chrono::steady_clock::time_point m_nextReconnect{};
    // Keep paging the last paired device while idle, so a speaker that was
    // switched off by rest mode (or simply turned off) is picked up again as
    // soon as it comes back. Off after an explicit Disconnect or StopRadio.
    std::atomic<bool> m_autoReconnect{false};
    // Set from the web thread when autostart is switched on; the radio thread
    // clears it and brings the next page forward.
    std::atomic<bool> m_reconnectNow{false};
    // Set by the wake-up handler (and by the transport itself) so the radio
    // thread reopens the controller instead of paging a stale HCI device.
    std::atomic<bool> m_reopenRadio{false};
    std::atomic<int> m_peerRssi{-128}; // live link signal, read in tick() on the radio thread

    // Boot-time autostart that could not find its USB adapter yet. Retried
    // from the radio thread for a short window; cleared once it succeeds,
    // once the user acts on the radio, or once the window closes.
    bool m_autostartPending = false;
    bool m_autostartNotified = false;
    std::chrono::steady_clock::time_point m_autostartDeadline{};
    std::chrono::steady_clock::time_point m_lastAutostartTry{};
    // the volume asked for from the page (raw, 0..127), so that its echo from the headset is not announced
    std::atomic<int> m_askedVolume{-1};
    int m_announcedVolume = -1; // radio thread only: the last volume seen

    // radio thread only
    std::optional<BdAddr> m_current; // the device of the session in progress
    bool m_serverUp = false;         // the HTTP server is listening

    HttpServer m_server;
};

} // namespace sono
