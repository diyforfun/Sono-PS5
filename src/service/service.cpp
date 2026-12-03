// SPDX-License-Identifier: GPL-3.0-or-later
#include "service/service.hpp"

#include <algorithm>
#include <charconv>
#include <chrono>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <map>
#include <thread>

#include "core/bluetooth/address.hpp"
#include "core/bluetooth/device_filter.hpp"
#include "core/ports/log.hpp"
#include "platform/posix/quit_signal.hpp"
#include "service/json.hpp"

namespace sono
{

namespace
{

constexpr int kScanMilliseconds = 30000;
constexpr std::size_t kMaxListed = 32;
// How long an idle radio waits before paging the last speaker again. A
// speaker that powers on after rest mode should be picked up in a few
// seconds; a failed page takes up to eight seconds by itself, so three
// seconds of gap keeps the retry useful without hammering the controller.
constexpr int kReconnectSeconds = 3;
// On the console's shared chip an AVDTP answer can go to the console instead
// of us: Discover or Set Configuration then times out on a perfectly good
// link. The device answers on the next fresh link, so retry the audio setup
// with a new page before giving the failure back to the user. Three attempts
// bound the wait at roughly a minute; a device that is really off still
// fails in connectTo() on the first attempt.
constexpr int kAudioSetupAttempts = 3;

bool validNode(std::string_view node)
{
    // "ugen" <bus> "." <address>
    if (node.size() < 7 || node.size() > 20 || node.substr(0, 4) != "ugen")
    {
        return false;
    }
    bool dot = false;
    for (std::size_t i = 4; i < node.size(); i++)
    {
        if (node[i] == '.' && !dot && i > 4 && i + 1 < node.size())
        {
            dot = true;
        }
        else if (node[i] < '0' || node[i] > '9')
        {
            return false;
        }
    }
    return dot;
}

} // namespace

Service::Service(IRadio& radio, IUsbDirectory& usb, HomeScreenShortcut& shortcut, SettingsFile& settings,
                 LogBuffer& log, std::string_view page, std::string model, std::string address, int port)
    : m_radio(radio), m_usb(usb), m_shortcut(shortcut), m_settings(settings), m_model(std::move(model)),
      m_address(std::move(address)), m_server(*this, usb, log, page, port)
{
    m_radio.setStreamObserver(
        [this](int rate, int queueMs, int pps, long packets) { publishStream(rate, queueMs, pps, packets); });
}

const char* Service::stateName(State state)
{
    switch (state)
    {
    case State::Idle:
        return "idle";
    case State::Scanning:
        return "scanning";
    case State::Connecting:
        return "connecting";
    case State::Streaming:
        return "streaming";
    }
    return "idle";
}

// ---------------------------------------------------------------------
// any thread
// ---------------------------------------------------------------------
Service::PostResult Service::post(std::string_view command, std::string_view address)
{
    Command wanted = Command::None;
    BdAddr parsed{};

    if (command == "scan")
    {
        wanted = Command::Scan;
    }
    else if (command == "connect")
    {
        wanted = Command::Connect;
    }
    else if (command == "forget")
    {
        wanted = Command::Forget;
    }
    else if (command == "disconnect")
    {
        m_disconnectRequested.store(true);
        // An explicit stop from the page is a decision, not a lost link: do
        // not page the device back behind the user's back.
        m_autoReconnect.store(false);
        return PostResult::Ok;
    }
    else if (command == "uninstall-shortcut")
    {
        // the console's home screen entry; the system's installer does the
        // work, nothing here touches the radio
        return m_shortcut.remove() ? PostResult::Ok : PostResult::NotAllowed;
    }
    else if (command == "quit")
    {
        m_quit.store(true);
        return PostResult::Ok;
    }
    else
    {
        return PostResult::NotAllowed;
    }

    if (wanted != Command::Scan)
    {
        if (address.empty() || !parseAddress(address, parsed))
        {
            return PostResult::BadAddress;
        }
    }

    // Removing a stored pairing is not radio work: it only deletes the key
    // and name files and never touches the live link. Allow it with a stream
    // in progress as long as the address is not the device being played, so
    // an idle paired headset can be removed without interrupting the audio.
    // The radio thread is stuck inside stream() then, so do this one inline
    // instead of queueing it on m_pending (which nobody would drain).
    bool forgetInline = false;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (m_pending.command != Command::None)
        {
            return PostResult::Busy;
        }
        if (m_state != State::Idle)
        {
            // Scanning only does an HCI inquiry: it never touches the audio
            // link or the pairing, so it is safe while a headset plays. The
            // radio thread is stuck in stream() then and cannot drain the
            // pending queue, so hand it a flag it can pick up in tick().
            if (wanted == Command::Scan)
            {
                m_scanRequested.store(true);
                return PostResult::Ok;
            }
            const bool isCurrent = m_current && *m_current == parsed;
            if (wanted != Command::Forget || isCurrent)
            {
                return PostResult::NotAllowed;
            }
            forgetInline = true;
        }
        else if (wanted != Command::Forget && !m_radioOn)
        {
            return PostResult::RadioOff;
        }
        if (!forgetInline)
        {
            m_pending.command = wanted;
            m_pending.address = parsed;
        }
        if (wanted == Command::Connect)
        {
            // an old Disconnect must not end this connection; one that comes
            // after this point must, even before the radio thread starts it
            m_disconnectRequested.store(false);
            // Show "connecting" the moment the request is accepted. The radio
            // thread may still be finishing its previous loop, so without this
            // the page would keep showing "not connected" until it starts.
            // publishStream() promotes this to "streaming" only once the first
            // media packet has really gone out (see below).
            m_state = State::Connecting;
            m_message = "connecting";
        }
    }

    if (forgetInline)
    {
        // no lock held: forget() and publishDevices() take it themselves
        m_radio.forget(parsed);
        forgetLastPeer(parsed);
        publishDevices();
    }
    return PostResult::Ok;
}

Service::PostResult Service::startRadio(std::string_view adapter, std::string_view node)
{
    std::string chosen;

    if (adapter == "external")
    {
        if (!validNode(node) || node == m_usb.internalNode())
        {
            return PostResult::BadAdapter;
        }
        chosen = std::string(node);
    }
    else if (adapter != "internal")
    {
        return PostResult::BadAdapter;
    }

    std::lock_guard<std::mutex> lock(m_mutex);
    if (m_pending.command != Command::None)
    {
        return PostResult::Busy;
    }
    if (m_radioOn || m_state != State::Idle)
    {
        return PostResult::NotAllowed;
    }
    m_pending.command = Command::StartRadio;
    m_pending.node = chosen;
    return PostResult::Ok;
}

Service::PostResult Service::stopRadio()
{
    std::lock_guard<std::mutex> lock(m_mutex);
    if (m_pending.command != Command::None)
    {
        return PostResult::Busy;
    }
    if (!m_radioOn || m_state != State::Idle)
    {
        return PostResult::NotAllowed;
    }
    m_pending.command = Command::StopRadio;
    return PostResult::Ok;
}

namespace
{
// the headset's raw volume (0..127) as a percentage; -1 stays -1
int volumePercent(int raw)
{
    return raw < 0 ? -1 : (raw * 100 + 63) / 127;
}
} // namespace

Service::PostResult Service::setVolume(std::string_view percent)
{
    int value = -1;
    const auto parsed = std::from_chars(percent.data(), percent.data() + percent.size(), value);

    if (parsed.ec != std::errc() || parsed.ptr != percent.data() + percent.size() || value < 0 || value > 100)
    {
        return PostResult::BadValue;
    }
    if (currentState() != State::Streaming || m_radio.volume() < 0)
    {
        return PostResult::NotAllowed;
    }
    const int raw = (value * 127 + 50) / 100;

    m_askedVolume.store(raw);
    m_radio.setVolume(raw);
    return PostResult::Ok;
}

Service::PostResult Service::setAutostart(std::string_view on)
{
    if (on != "0" && on != "1")
    {
        return PostResult::BadValue;
    }
    std::lock_guard<std::mutex> lock(m_mutex);

    if (on == "1")
    {
        if (!m_radioOn)
        {
            return PostResult::RadioOff;
        }
        // An adapter with no VID/PID cannot be found again after a restart.
        // The console's own chip has no node and is always there: save the
        // zero VID/PID as the marker for "start it at boot".
        if (!m_adapterNode.empty() && m_adapterVid == 0)
        {
            return PostResult::NotAllowed;
        }
        m_saved.vid = m_adapterVid;
        m_saved.pid = m_adapterPid;
    }
    m_saved.autostart = on == "1";
    // Turning the switch on while the radio is up should reconnect as well;
    // turning it off stops the idle retry immediately. The radio thread
    // handles the timing when it picks up the flag.
    m_autoReconnect = m_saved.autostart && m_radioOn;
    m_reconnectNow.store(true);
    if (!m_settings.save(m_saved))
    {
        logLine("settings: could not save the settings file");
    }
    return PostResult::Ok;
}

Service::PostResult Service::setQuality(std::string_view quality)
{
    if (quality != "0" && quality != "1")
    {
        return PostResult::BadValue;
    }
    const int chosen = quality == "1" ? 1 : 0;
    std::lock_guard<std::mutex> lock(m_mutex);

    m_saved.quality = chosen;
    if (!m_settings.save(m_saved))
    {
        logLine("settings: could not save the settings file");
    }
    m_radio.setQuality(chosen);
    return PostResult::Ok;
}

Service::PostResult Service::setNetwork(std::string_view who)
{
    if (who != "lan" && who != "local")
    {
        return PostResult::BadValue;
    }
    std::lock_guard<std::mutex> lock(m_mutex);

    m_saved.localOnly = who == "local";
    if (!m_settings.save(m_saved))
    {
        logLine("settings: could not save the settings file");
    }
    m_restartServer.store(true);
    return PostResult::Ok;
}

bool Service::localOnly()
{
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_saved.localOnly;
}

std::string Service::statusJson()
{
    Json json;

    std::lock_guard<std::mutex> lock(m_mutex);
    const bool idle = m_state == State::Idle;

    // The signal of the connected device. A playing device does not answer an
    // inquiry, so prefer the live HCI Read RSSI sampled in tick(); fall back to
    // the last scan's value for controllers that do not support that command.
    int peerRssi = m_peerRssi.load();
    unsigned peerCod = 0;
    for (const DeviceInfo& device : m_devices)
    {
        if (device.address == m_peerAddress)
        {
            if (peerRssi == -128)
            {
                peerRssi = device.rssi;
            }
            peerCod = device.cod;
            break;
        }
    }

    json.beginObject()
        .key("state")
        .value(stateName(m_state))
        .key("message")
        .value(m_message)
        .key("peer")
        .beginObject()
        .key("name")
        .value(idle ? std::string_view() : std::string_view(m_peerName))
        .key("addr")
        .value(idle ? std::string_view() : std::string_view(m_peerAddress))
        .key("rssi")
        .value(peerRssi)
        .key("cod")
        .value(peerCod)
        .endObject()
        .key("volume")
        .value(volumePercent(m_radio.volume()))
        .key("quality")
        .value(m_saved.quality)
        .key("network")
        .value(m_saved.localOnly ? "local" : "lan")
        .key("stream")
        .beginObject()
        .key("rate")
        .value(m_stream.rate)
        .key("pps")
        .value(m_stream.packetsPerSecond)
        .key("queue_ms")
        .value(m_stream.queueMs)
        .key("packets")
        .value(m_stream.packets)
        .endObject()
        .key("radio")
        .beginObject()
        .key("on")
        .value(m_radioOn)
        .key("adapter")
        .value(m_adapterNode.empty() ? "internal" : "external")
        .key("device")
        .value(m_adapterNode)
        .key("autostart")
        .value(m_saved.autostart)
        .key("foreign_requests")
        .value(m_radio.foreignRequests())
        .endObject()
        .endObject();
    return json.take();
}

std::string Service::devicesJson()
{
    Json json;

    std::lock_guard<std::mutex> lock(m_mutex);
    json.beginArray();
    for (const DeviceInfo& device : m_devices)
    {
        json.beginObject()
            .key("addr")
            .value(device.address)
            .key("name")
            .value(device.name)
            .key("rssi")
            .value(device.rssi)
            .key("cod")
            .value(device.cod)
            .key("bonded")
            .value(device.bonded)
            .key("connected")
            .value(device.connected)
            .key("other")
            .value(device.other)
            .endObject();
    }
    json.endArray();
    return json.take();
}

void Service::publishStream(int rate, int queueMs, int packetsPerSecond, long packets)
{
    std::lock_guard<std::mutex> lock(m_mutex);
    m_stream = StreamInfo{rate, queueMs, packetsPerSecond, packets};
    // "Connected" means sound is actually reaching the device, not merely
    // that paging/AVDTP succeeded. The stream loop reports the packet count;
    // promote to Streaming on the first packet it really sent. Until then the
    // page keeps saying "connecting".
    if (packets > 0 && m_state == State::Connecting)
    {
        m_state = State::Streaming;
        m_message = "streaming to " + m_peerName;
    }
}

// ---------------------------------------------------------------------
// radio thread
// ---------------------------------------------------------------------
void Service::setState(State state, const char* fmt, ...)
{
    char text[128];
    va_list args;

    va_start(args, fmt);
    std::vsnprintf(text, sizeof text, fmt, args);
    va_end(args);

    std::lock_guard<std::mutex> lock(m_mutex);
    m_state = state;
    m_message = text;
}

Service::Pending Service::takePending()
{
    std::lock_guard<std::mutex> lock(m_mutex);
    Pending taken = m_pending;
    m_pending = Pending{};
    return taken;
}

// Scan results first, then paired devices that were not seen. A scan result
// without a name keeps the name saved with the bond.
void Service::publishDevices()
{
    // Keep what an earlier inquiry taught us about each device. A playing
    // device does not answer a new inquiry, and bonded entries carry neither
    // RSSI nor class, so without this the page loses both the signal and the
    // headset/speaker icon as soon as a session starts.
    std::map<std::string, DeviceInfo> known;
    std::optional<BdAddr> current;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        current = m_current;
        for (const DeviceInfo& old : m_devices)
        {
            if (old.rssi > -128 || old.cod != 0)
            {
                known[old.address] = old;
            }
        }
    }

    std::vector<DeviceInfo> devices;

    for (const BtDevice& found : m_radio.devices())
    {
        if (devices.size() >= kMaxListed)
        {
            break;
        }
        DeviceInfo info;
        info.address = addressString(found.address);
        info.name = found.name;
        // dBm is negative; a controller returning 0 means "no reading".
        // Keep -128 for those so the page shows a dash instead of "0 dBm".
        info.rssi = (found.rssi >= 0 || found.rssi < -128) ? -128 : found.rssi;
        info.cod = found.classOfDevice;
        info.other = isJunkDevice(found.classOfDevice, found.name);
        info.bonded = m_radio.hasBond(found.address);
        info.connected = current == found.address;
        const auto it = known.find(info.address);
        if (it != known.end())
        {
            if (info.rssi == -128)
            {
                info.rssi = it->second.rssi;
            }
            if (info.cod == 0)
            {
                info.cod = it->second.cod;
            }
        }
        devices.push_back(std::move(info));
    }
    addBondedDevices(devices, known, current);

    std::lock_guard<std::mutex> lock(m_mutex);
    m_devices = std::move(devices);
}

// Names the unnamed entries from their bonds, and appends the bonded devices
// that are not in the list yet.
void Service::addBondedDevices(std::vector<DeviceInfo>& devices, const std::map<std::string, DeviceInfo>& known,
                               const std::optional<BdAddr>& current)
{
    const std::vector<BondEntry> bonds = m_radio.bonds();

    for (DeviceInfo& info : devices)
    {
        for (const BondEntry& bond : bonds)
        {
            if (info.name.empty() && info.address == addressString(bond.peer))
            {
                info.name = bond.name;
                if (info.cod == 0)
                {
                    info.cod = bond.classOfDevice;
                }
            }
        }
    }
    for (const BondEntry& bond : bonds)
    {
        const std::string address = addressString(bond.peer);
        const bool seen = std::any_of(devices.begin(), devices.end(),
                                      [&address](const DeviceInfo& info) { return info.address == address; });

        if (devices.size() >= kMaxListed)
        {
            break;
        }
        if (seen)
        {
            continue;
        }
        DeviceInfo info;
        info.address = address;
        info.name = bond.name;
        info.bonded = true;
        info.connected = current == bond.peer;
        info.cod = bond.classOfDevice;
        const auto it = known.find(address);
        if (it != known.end())
        {
            info.rssi = it->second.rssi;
            info.cod = it->second.cod;
        }
        devices.push_back(std::move(info));
    }
}

// A newer copy found us by name and asked us (SIGTERM) to step aside; take
// exactly the same, peaceful path "quit" from the web interface does: finish
// what is running, then stop. Checked in tick() and in run()'s loop: a session
// blocks the loop for as long as it runs, but tick() keeps being called from
// inside BtStack::poll(), which a stream calls too; and tick() is never
// called while idle with the radio off, which the loop iterates through.
bool Service::checkQuitSignal()
{
    if (!takeQuitRequestedFlag())
    {
        return false;
    }
    logLine("service: asked by a newer copy to quit");
    m_quit.store(true);
    return true;
}

// The console stops payloads with SIGSTOP/SIGCONT when entering and leaving
// rest mode. A SIGTERM delivered during that stop is not a request to end
// this run: drop it once we see the wake-up, then watch for a fresh one.
// A real "new copy" SIGTERM sent after the wake still quits normally.
bool Service::checkResumeSignal()
{
    if (!takeResumeRequestedFlag())
    {
        return false;
    }
    flushLog();
    logLine("service: resumed after rest mode");
    discardQuitRequestedFlag();
    restartServerIfFailed();
    // A console that slept with the speaker on comes back with the speaker
    // switched off. Its pairing is still saved, so keep paging it until the
    // user switches it on again. The idle loop does the actual retry.
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        if (m_radioOn)
        {
            // Rest mode re-enumerates USB devices. The fd held by the HCI
            // transport is stale on the other side of the wake, even though
            // the web server and the process are still alive. Reopen it
            // before trying to page the speaker again.
            m_reopenRadio.store(true);
            if (m_saved.autostart)
            {
                m_autoReconnect.store(true);
                m_nextReconnect = std::chrono::steady_clock::now();
            }
        }
    }
    return true;
}

// called by the radio's poll about once a second
void Service::tick()
{
    checkResumeSignal();
    checkQuitSignal();
    flushLog();
    {
        const std::string name = m_radio.peerName();
        const std::string address = m_radio.peerAddress();
        std::lock_guard<std::mutex> lock(m_mutex);

        m_peerName = name;
        m_peerAddress = address;
    }
    // Read the live link signal on the radio thread (HCI commands must not be
    // issued from the web threads). linkRssi() is non-blocking now: it just
    // queues an HCI command and returns the last latched answer. A controller
    // that does not answer keeps its previous value instead of a dash.
    const State state = currentState();
    if (state == State::Streaming)
    {
        const int live = m_radio.linkRssi();
        if (live > -128 && live < 0)
        {
            m_peerRssi.store(live);
            // Keep the paired-device row in sync too: the device list is
            // served from m_devices, not from /api/status.
            std::lock_guard<std::mutex> lock(m_mutex);
            for (DeviceInfo& device : m_devices)
            {
                if (device.connected && device.address == m_peerAddress)
                {
                    device.rssi = live;
                    break;
                }
            }
        }
    }
    else if (state == State::Idle)
    {
        m_peerRssi.store(-128);
    }
    announceVolume();

    // A scan requested while streaming/connecting: the main loop cannot see
    // the pending queue then, so start it here on the radio thread. It is
    // non-blocking: poll() collects the results while the audio keeps flowing.
    // Inquiry never touches the audio link or the pairing; keep the state as
    // it is so a Playing/Connecting headset is not mislabelled. Idle scans
    // go through the main loop's pending queue, so just drop the flag there.
    if (m_scanRequested.exchange(false))
    {
        if (state != State::Idle && state != State::Scanning)
        {
            logLine("scan: running an inquiry while busy, the audio link is untouched");
            m_radio.scanAsyncStart(kScanMilliseconds);
        }
    }
    // Keep the page updated as devices answer the non-blocking inquiry, and
    // publish once more on the tick when the inquiry finishes so the last
    // replies are not lost when scanAsyncActive() goes false.
    const bool scanning = m_radio.scanAsyncActive();
    if (scanning || m_scanWasActive)
    {
        publishDevices();
    }
    m_scanWasActive = scanning;

    // A name learned while streaming arrives after the inquiry has ended, so
    // the scan transitions above do not cover it. Publish as soon as the radio
    // reports a change instead of waiting for the user to scan again.
    if (m_radio.consumeDevicesDirty())
    {
        publishDevices();
    }

    if (state == State::Scanning || state == State::Idle)
    {
        publishDevices();
    }
    // a disconnect or quit during a session ends it; when no session is
    // running the request has nothing to stop and must not linger
    if (state != State::Idle && state != State::Scanning && (m_disconnectRequested.load() || m_quit.load()))
    {
        m_radio.requestStop();
    }
    applyNetwork();
}

// Shows a volume change that came from the headset's own buttons. This runs
// once a second, so a button held down gives one message with the last value.
void Service::announceVolume()
{
    const int volume = m_radio.volume();

    if (volume == m_announcedVolume)
    {
        return;
    }
    const bool first = m_announcedVolume < 0;

    m_announcedVolume = volume;
    if (volume < 0 || first)
    {
        m_askedVolume.store(-1);
    }
    else if (volume == m_askedVolume.load())
    {
        m_askedVolume.store(-1); // the answer to the volume set from the page
    }
    else
    {
        notify("Headset volume %d%%", volumePercent(volume));
    }
}

// Connects out (address) or takes over a link a paired device opened
// (address == nullptr), then streams until the device leaves.
void Service::runSession(bool capturing, const BdAddr* address)
{
    const char* failure = nullptr;
    const auto begun = std::chrono::steady_clock::now();
    const auto secondsSince = [](std::chrono::steady_clock::time_point from) {
        return std::chrono::duration<double>(std::chrono::steady_clock::now() - from).count();
    };

    if (address == nullptr)
    {
        m_disconnectRequested.store(false); // a device dialled in: an old request does not end this session
    }
    if (address != nullptr)
    {
        m_radio.resetAudio();
        {
            std::lock_guard<std::mutex> lock(m_mutex);
            m_current = *address;
        }
        setState(State::Connecting, "connecting to %s", addressText(*address).c_str());
        if (!m_radio.connectTo(*address))
        {
            // a paired device that failed to connect is tried again from the
            // page: the key is kept, so the next Connect is a short one
            failure = m_radio.hasBond(*address) ? "could not connect; press Connect again" : "could not connect";
        }
    }
    else
    {
        setState(State::Connecting, "a paired device is connecting");
        if (!m_radio.adoptIncoming())
        {
            failure = "the link could not be secured";
        }
    }
    const double linkSeconds = secondsSince(begun);

    if (failure == nullptr && address == nullptr)
    {
        setState(State::Connecting, "setting up audio");
        if (!m_radio.startAudio(false))
        {
            failure = "audio setup failed; press Connect again";
            m_radio.stopAudio();
        }
    }
    if (failure == nullptr && address != nullptr)
    {
        for (int attempt = 1; attempt <= kAudioSetupAttempts; attempt++)
        {
            if (attempt == 1)
            {
                setState(State::Connecting, "setting up audio");
            }
            else
            {
                setState(State::Connecting, "setting up audio (try %d)", attempt);
            }
            if (m_radio.startAudio(true))
            {
                break;
            }
            m_radio.stopAudio();
            if (attempt == kAudioSetupAttempts)
            {
                failure = "audio setup failed; press Connect again";
                break;
            }
            logLine("connect: audio setup failed, paging again (try %d)", attempt + 1);
            m_radio.disconnect();
            m_radio.resetAudio();
            if (!m_radio.connectTo(*address))
            {
                failure = "could not connect; press Connect again";
                break;
            }
        }
    }
    if (failure == nullptr)
    {
        // Keep the device we just reached for the next run: a speaker that
        // is already on should be paged as soon as the radio opens again.
        if (address != nullptr)
        {
            rememberLastPeer(*address);
        }
        else
        {
            BdAddr dialledIn{};

            if (parseAddress(m_radio.peerAddress(), dialledIn))
            {
                rememberLastPeer(dialledIn);
            }
        }
        logLine("connect: link %.1f s, audio %.1f s, until the stream %.1f s", linkSeconds,
                secondsSince(begun) - linkSeconds, secondsSince(begun));
        tick();
        // A headset scanned without a name (Sony and others skip EIR) often
        // only reveals it during the link. Persist it now so the paired list
        // shows the name instead of the address, not just the bare key.
        m_radio.savePeerName();
        tick();
        // The bond now exists even though the radio thread stays busy with
        // the stream. Publish here so the page can move the device from
        // "nearby" to "paired" immediately instead of waiting for the
        // session to end.
        publishDevices();
        // Still Connecting here. publishStream() flips it to Streaming when
        // the stream loop reports its first media packet, so the page cannot
        // say "connected" while there is no sound yet.
        m_radio.stream(capturing);
        m_radio.stopAudio();
    }
    m_radio.disconnect();
    m_radio.resetAudio();
    m_radio.listenAudio();
    // a device we failed to pair with leaves no name file behind
    if (failure != nullptr && address != nullptr && !m_radio.hasBond(*address))
    {
        m_radio.forget(*address);
    }
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_current.reset();
    }
    publishStream(0, 0, 0, 0);
    setState(State::Idle, "%s", failure != nullptr ? failure : "stream ended");
    publishDevices();
}

Service::State Service::currentState()
{
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_state;
}

bool Service::radioIsOn()
{
    std::lock_guard<std::mutex> lock(m_mutex);
    return m_radioOn;
}

bool Service::openRadio(const std::string& node)
{
    UsbDevice usb;
    const char* which = node.empty() ? m_usb.internalNode() : node.c_str();
    const std::string& model = m_model;

    // what this is running on, for the log: a console of another model may
    // have another chip
    const bool known = m_usb.nodeInfo(which, usb);

    if (known)
    {
        logLine("radio: console %s, %s adapter %s %04x:%04x (USB class %02x/%02x/%02x)",
                !model.empty() ? model.c_str() : "(model unknown)", node.empty() ? "internal" : "external", which,
                usb.vid, usb.pid, usb.deviceClass, usb.subClass, usb.protocol);
    }
    else
    {
        logLine("radio: console %s, %s adapter %s (no device information)",
                !model.empty() ? model.c_str() : "(model unknown)", node.empty() ? "internal" : "external", which);
    }

    setState(State::Connecting, "starting the %s Bluetooth", node.empty() ? "internal" : "external");
    if (!m_radio.open(node))
    {
        std::string why = m_radio.openError();

        if (why.empty())
        {
            why = node.empty() ? "the controller is busy" : "the adapter did not answer";
        }
        notify("%s", why.c_str());
        setState(State::Idle, "radio off: %s", why.c_str());
        return false;
    }
    m_radio.setTick([this] { tick(); });
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_radioOn = true;
        m_adapterNode = node;
        m_adapterVid = known && !node.empty() ? usb.vid : 0;
        m_adapterPid = known && !node.empty() ? usb.pid : 0;
    }
    setState(State::Idle, "ready");
    // autostart is the page's "connect at start" switch. Keep its intent for
    // the whole run: if the speaker drops out (rest mode, battery, range),
    // page it again while idle until it comes back or the user stops us.
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_autoReconnect = m_saved.autostart;
    }
    m_nextReconnect = std::chrono::steady_clock::now() + std::chrono::seconds(kReconnectSeconds);
    reconnectLastPeer();
    return true;
}

void Service::closeRadio()
{
    if (!radioIsOn())
    {
        return;
    }
    m_radio.close();
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_radioOn = false;
    }
    m_autoReconnect.store(false);
    setState(State::Idle, "radio off");
}

void Service::reopenRadio()
{
    std::string node;
    std::uint16_t vid = 0, pid = 0;

    {
        std::lock_guard<std::mutex> lock(m_mutex);
        node = m_adapterNode;
        vid = m_adapterVid;
        pid = m_adapterPid;
    }
    logLine("radio: reopening the controller after a USB reset");
    closeRadio();

    // An external adapter comes back under a different /dev/ugenX.Y node
    // after rest mode. Find it by the VID/PID saved when we opened it.
    if (!node.empty() && vid != 0)
    {
        bool found = false;
        for (const UsbDevice& adapter : m_usb.adapters())
        {
            if (adapter.vid == vid && adapter.pid == pid)
            {
                if (adapter.node != node)
                {
                    logLine("radio: the adapter moved from %s to %s", node.c_str(), adapter.node.c_str());
                }
                node = adapter.node;
                found = true;
                break;
            }
        }
        if (!found)
        {
            logLine("radio: the saved adapter (%04x:%04x) is not enumerated yet", vid, pid);
        }
    }
    if (!openRadio(node))
    {
        // Retry for a short window, like the boot-time autostart: the USB
        // tree can take a moment to come back after a wake.
        std::lock_guard<std::mutex> lock(m_mutex);
        m_autostartPending = true;
        m_autostartNotified = false;
        m_autostartDeadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
    }
    else
    {
        publishDevices();
    }
}

void Service::loadSettings()
{
    const Settings saved = m_settings.load();
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        m_saved = saved;
    }
    m_radio.setQuality(saved.quality);
    m_server.setLocalOnly(saved.localOnly);
    m_autostartPending = saved.autostart;
    m_autostartNotified = false;
    m_autostartDeadline = std::chrono::steady_clock::now() + std::chrono::seconds(30);
}

void Service::applyNetwork()
{
    if (!m_restartServer.exchange(false))
    {
        return;
    }
    bool localOnly;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        localOnly = m_saved.localOnly;
    }
    m_server.stop(); // waits for the requests being served, the one that asked for this included
    m_server.setLocalOnly(localOnly);
    m_serverUp = m_server.start();
    if (!m_serverUp)
    {
        logLine("web: could not start the HTTP server again, will keep trying");
    }
}

void Service::restartServerIfFailed()
{
    if (!m_serverUp || !m_server.failed())
    {
        return;
    }
    logLine("web: the listening socket failed, starting the HTTP server again");
    m_server.stop();
    m_serverUp = m_server.start();
    if (!m_serverUp)
    {
        logLine("web: the HTTP server is still not listening");
    }
}

void Service::rememberLastPeer(const BdAddr& peer)
{
    const std::string text = addressString(peer);
    std::lock_guard<std::mutex> lock(m_mutex);

    if (m_saved.lastPeer == text)
    {
        return;
    }
    m_saved.lastPeer = text;
    if (!m_settings.save(m_saved))
    {
        logLine("settings: could not save the last connected device");
    }
}

void Service::forgetLastPeer(const BdAddr& peer)
{
    std::lock_guard<std::mutex> lock(m_mutex);

    if (m_saved.lastPeer != addressString(peer))
    {
        return;
    }
    m_saved.lastPeer.clear();
    if (!m_settings.save(m_saved))
    {
        logLine("settings: could not save the settings file");
    }
}

// A paired speaker that is already switched on is expected to be playing
// again when Sono starts. The stack waits for the device to dial in, which
// does not always happen; page the last device ourselves as well.
void Service::reconnectLastPeer()
{
    std::string last;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        last = m_saved.lastPeer;
    }
    BdAddr peer{};

    if (last.empty() || !parseAddress(last, peer) || !m_radio.hasBond(peer))
    {
        return;
    }
    logLine("radio: paging the last connected device %s", last.c_str());
    if (post("connect", last) != PostResult::Ok)
    {
        logLine("radio: could not start the automatic reconnect");
    }
}

void Service::maybeAutoReconnect()
{
    if (!m_autoReconnect.load())
    {
        return;
    }
    if (currentState() != State::Idle || !radioIsOn())
    {
        return;
    }
    const auto now = std::chrono::steady_clock::now();
    // A switch flipped on the page asks for an immediate attempt.
    const bool nowRequested = m_reconnectNow.exchange(false);
    if (!nowRequested && now < m_nextReconnect)
    {
        return;
    }
    m_nextReconnect = now + std::chrono::seconds(kReconnectSeconds);

    std::string last;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        last = m_saved.lastPeer;
    }
    BdAddr peer{};
    if (last.empty() || !parseAddress(last, peer) || !m_radio.hasBond(peer))
    {
        return;
    }
    logLine("radio: paging the last connected device %s again", last.c_str());
    if (post("connect", last) != PostResult::Ok)
    {
        logLine("radio: could not start the automatic reconnect");
    }
}

bool Service::autostartRadio()
{
    Settings saved;
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        saved = m_saved;
    }
    if (!saved.autostart || radioIsOn())
    {
        // nothing wanted, or the user/radio thread already opened it
        m_autostartPending = false;
        return true;
    }
    // A zero VID/PID is the console's own chip, which has no USB node to
    // enumerate. It is part of the machine, so there is nothing to wait for:
    // try to open it now and keep retrying briefly if the system still holds it.
    if (saved.vid == 0 && saved.pid == 0)
    {
        logLine("radio: starting the console's own Bluetooth at boot");
        if (openRadio(""))
        {
            m_autostartPending = false;
            publishDevices();
            return true;
        }
        if (!m_autostartNotified)
        {
            m_autostartNotified = true;
            notify("Sono: the console's Bluetooth is busy; trying again");
        }
        return false;
    }
    for (const UsbDevice& adapter : m_usb.adapters())
    {
        if (adapter.vid == saved.vid && adapter.pid == saved.pid)
        {
            logLine("radio: starting with the USB adapter of the last run (%04x:%04x)", saved.vid, saved.pid);
            if (openRadio(adapter.node))
            {
                m_autostartPending = false;
                publishDevices();
                return true;
            }
            // the adapter was found but refused to open; stop retrying, the
            // failure reason is already on screen and in the log
            m_autostartPending = false;
            return false;
        }
    }
    // Not enumerated yet. On a cold boot the USB tree can come up late, so
    // stay pending and let retryAutostart() try again; only tell the user once.
    if (!m_autostartNotified)
    {
        m_autostartNotified = true;
        logLine("radio: the USB adapter of the last run (%04x:%04x) is not plugged in", saved.vid, saved.pid);
        notify("Sono: the saved USB adapter is not plugged in");
    }
    return false;
}

void Service::retryAutostart()
{
    if (!m_autostartPending)
    {
        return;
    }
    const auto now = std::chrono::steady_clock::now();
    if (now >= m_autostartDeadline)
    {
        m_autostartPending = false; // give up quietly, the user can start it by hand
        return;
    }
    // one USB enumeration per second is enough, the idle loop runs faster
    if (now - m_lastAutostartTry < std::chrono::seconds(1))
    {
        return;
    }
    m_lastAutostartTry = now;
    autostartRadio();
}

bool Service::run(bool capturing)
{
    loadSettings();
    m_serverUp = m_server.start();
    if (!m_serverUp)
    {
        logLine("web: could not start the HTTP server, will keep trying");
    }
    publishDevices();
    setState(State::Idle, "radio off");
    if (!m_address.empty() && m_server.port() > 0 && !localOnly())
    {
        notify("Sono ready: open http://%s:%d", m_address.c_str(), m_server.port());
    }
    else
    {
        notify("Sono ready: open its entry on the home screen");
    }

    autostartRadio();

    auto lastServerTry = std::chrono::steady_clock::now();

    while (!m_quit.load())
    {
        checkResumeSignal();
        if (checkQuitSignal())
        {
            continue;
        }
        applyNetwork();
        const bool serverFailed = m_serverUp && m_server.failed();

        restartServerIfFailed();
        // started at boot, the network may not be up yet
        if (serverFailed)
        {
            lastServerTry = std::chrono::steady_clock::now();
        }
        if (!m_serverUp && std::chrono::steady_clock::now() - lastServerTry > std::chrono::seconds(2))
        {
            lastServerTry = std::chrono::steady_clock::now();
            m_serverUp = m_server.start();
        }
        const Pending pending = takePending();

        switch (pending.command)
        {
        case Command::StartRadio:
            m_autostartPending = false; // the user started it by hand
            openRadio(pending.node);
            publishDevices();
            break;
        case Command::StopRadio:
            m_autostartPending = false; // don't reopen it behind the user's back
            closeRadio();
            publishDevices();
            break;
        case Command::Scan:
            setState(State::Scanning, "scanning");
            m_radio.scan(kScanMilliseconds);
            publishDevices();
            setState(State::Idle, "scan finished");
            break;
        case Command::Connect:
            runSession(capturing, &pending.address);
            break;
        case Command::Forget:
            m_radio.forget(pending.address);
            forgetLastPeer(pending.address);
            publishDevices();
            break;
        case Command::None:
            if (!radioIsOn())
            {
                retryAutostart();
                std::this_thread::sleep_for(std::chrono::milliseconds(200));
                break;
            }
            m_radio.poll(200);
            if (m_radio.linkUp())
            {
                runSession(capturing, nullptr);
            }
            else if (m_reopenRadio.exchange(false) || m_radio.broken())
            {
                // The USB adapter was re-enumerated by rest mode (or
                // unplugged): all HCI commands now fail with ENOTTY. Paging
                // it again would only fill the log, so open it afresh.
                reopenRadio();
            }
            else
            {
                // Nothing dialled in. A speaker that powered off during rest
                // mode and is now back waits to be paged, so do it ourselves.
                maybeAutoReconnect();
            }
            break;
        }
    }
    logLine("service: stopping");
    if (m_serverUp)
    {
        m_server.stop();
    }
    closeRadio();
    return true;
}

} // namespace sono
