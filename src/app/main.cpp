// SPDX-License-Identifier: GPL-3.0-or-later
// The composition root: builds the real objects of the console, wires them
// together and runs the service. Nothing else in the program knows which
// implementation sits behind an interface.
#include <cerrno>
#include <chrono>
#include <cstring>
#include <string>
#include <thread>
#include <vector>

#include <fcntl.h>
#include <sys/file.h>
#include <sys/stat.h>
#include <sys/thr.h>
#include <unistd.h>

#include "core/audio/avcap_capture.hpp"
#include "core/bluetooth/usb_hci_transport.hpp"
#include "core/ports/clock.hpp"
#include "core/ports/log.hpp"
#include "core/radio.hpp"
#include "icon_png.h"
#include "platform/posix/file_bond_store.hpp"
#include "platform/posix/file_firmware_store.hpp"
#include "platform/posix/log_file.hpp"
#include "platform/posix/net_address.hpp"
#include "platform/posix/quit_signal.hpp"
#include "platform/ps5/avcap_library.hpp"
#include "platform/ps5/console_model.hpp"
#include "platform/ps5/notification.hpp"
#include "platform/ps5/process_identity.hpp"
#include "platform/ps5/ps5_system.hpp"
#include "platform/ps5/ps5_usb_directory.hpp"
#include "platform/ps5/ugen_device.hpp"
#include "service/app_log.hpp"
#include "service/home_screen_shortcut.hpp"
#include "service/service.hpp"
#include "service/settings.hpp"
#include "web_page.h"
#ifdef SONO_EMBED_SELF
#include "self_elf.h"
#endif

// The version comes from the VERSION file, through the build.
#ifndef SONO_VERSION
#define SONO_VERSION "unknown"
#endif

namespace
{

constexpr const char* kDirBase = "/data/sono";
constexpr const char* kLogPath = "/data/sono/sono.log";
constexpr const char* kLockPath = "/data/sono/sono.lock";
constexpr const char* kSettingsPath = "/data/sono/settings";
// What this process calls itself (thr_set_name), and so what it looks for
// when checking whether a copy of it is already running. The data directory,
// lock file, bonds and settings below are stable, so sending this payload
// replaces a running copy instead of leaving two stacks fighting over the
// same Bluetooth radio.
constexpr const char* kProcessName = "sono.elf";

// The home screen tile opens the web interface, which needs this payload to
// be running. The cached page asks elfldr to load this copy (Kraken Mount's
// "start on open"). Stage 2 of the build embeds stage 1, so a newly sent ELF
// always refreshes the copy the tile starts, without another upload.
void saveSelfCopy()
{
#ifndef SONO_EMBED_SELF
    return;
#else
    if (self_elf_len == 0)
    {
        return;
    }
    ::mkdir(kDirBase, 0755); // already there on a normal run
    const std::string path = std::string(kDirBase) + "/sono.elf";

    int fd = ::open(path.c_str(), O_RDONLY);
    if (fd >= 0)
    {
        std::vector<unsigned char> previous(self_elf_len);
        const ssize_t got = ::read(fd, previous.data(), previous.size());
        ::close(fd);
        if (got == static_cast<ssize_t>(self_elf_len) && std::memcmp(previous.data(), self_elf, self_elf_len) == 0)
        {
            return; // already the same bytes
        }
    }

    const std::string temporary = path + ".tmp";
    fd = ::open(temporary.c_str(), O_WRONLY | O_CREAT | O_TRUNC, 0755);
    if (fd < 0)
    {
        sono::logLine("self-copy: cannot write %s (errno %d)", temporary.c_str(), errno);
        return;
    }
    const bool written = ::write(fd, self_elf, self_elf_len) == static_cast<ssize_t>(self_elf_len) && ::fsync(fd) == 0;
    ::close(fd);
    if (!written || ::rename(temporary.c_str(), path.c_str()) != 0)
    {
        ::unlink(temporary.c_str());
        sono::logLine("self-copy: could not save %s (errno %d)", path.c_str(), errno);
        return;
    }
    sono::logLine("self-copy: saved %s (%u bytes): the home screen tile starts it", path.c_str(), self_elf_len);
#endif
}

// Takes the lock on `lockFd`, replacing an older copy if one is running, and
// serves until told to quit. 0 on a normal end, 1 when another copy keeps the
// lock.
int run(sono::LogBuffer& buffer, int lockFd)
{
    // an exclusive lock, released when the file is closed or the process ends
    bool haveLock = flock(lockFd, LOCK_EX | LOCK_NB) == 0;

    if (!haveLock)
    {
        // The lock is taken by an older copy that is still serving: find it by
        // name (not by probing its web server, which may not be up yet) and ask
        // it to quit peacefully, then wait for it (it may be in the middle of a
        // connection attempt, or just finishing a stream).
        constexpr int kAttempts = 400;
        constexpr std::chrono::milliseconds kPause{250};
        const pid_t other = sono::askOtherInstanceToQuit(kProcessName);

        if (other >= 0)
        {
            sono::logLine("asked the running copy (pid %d) to quit", static_cast<int>(other));
            sono::notify("Sono: closing the running copy, starting the new one");
            for (int i = 0; i < kAttempts && !haveLock; i++)
            {
                std::this_thread::sleep_for(kPause);
                haveLock = flock(lockFd, LOCK_EX | LOCK_NB) == 0;
            }
        }
    }
    if (!haveLock)
    {
        sono::logLine("another copy is already running");
        sono::notify("Sono: already running");
        return 1;
    }

    // Only now claim the name: an older copy is either gone or was never
    // there, so a lookup never has two processes under it to tell apart —
    // including this one, briefly, had it claimed the name before knowing it
    // would actually get to keep running.
    thr_set_name(-1, kProcessName); // -1: the calling thread
    saveSelfCopy();                 // before the UI can be opened from the tile

    sono::AvcapLibrary avcap;
    sono::AvcapCapture capture(avcap);
    // -1 the library could not be loaded, 0 the capture is not running yet, 1 running
    const int opened = avcap.load() ? (capture.start() ? 1 : 0) : -1;

    if (opened < 0)
    {
        sono::notify("capture unavailable - see log");
        sono::logLine("Sono done");
        return 0;
    }

    sono::SystemClock clock;
    sono::UgenDevice usbDevice;
    sono::UsbHciTransport transport(usbDevice, clock, sono::kConsoleBluetoothNode);
    sono::FileBondStore bonds(kDirBase);
    sono::FileFirmwareStore firmware(std::string(kDirBase) + "/firmware");
    sono::Ps5UsbDirectory usb;
    sono::Radio radio(transport, bonds, usb, firmware, capture, clock);
    sono::Ps5AppInstaller installer;
    sono::HomeScreenShortcut shortcut(installer,
                                      std::string_view(reinterpret_cast<const char*>(icon_png), icon_png_len));

    // The home screen entry that opens the web interface.
    shortcut.install(sono::kDefaultPort);

    sono::SettingsFile settings(kSettingsPath);
    sono::Service service(radio, usb, shortcut, settings, buffer,
                          std::string_view(reinterpret_cast<const char*>(web_page), web_page_len),
                          sono::consoleModelName(), sono::localIpv4Address());

    service.run(opened == 1); // true = the capture is already running
    capture.close();
    sono::logLine("Sono done");
    return 0;
}

} // namespace

int main()
{
    // Must be armed before anything below runs: a copy racing to replace
    // us could send SIGTERM before we are ready to treat it as "quit
    // peacefully" rather than its default disposition (terminate at once).
    sono::installQuitSignalHandling();
    // Entering and leaving PS5 rest mode stops and continues the payload.
    // Without this handler the wake-up is invisible and a SIGTERM that
    // arrived during the suspension can end Sono right after the wake.
    sono::installLifecycleSignalHandling();

    sono::LogBuffer buffer;
    sono::LogFile file;
    sono::AppLog log(buffer, [&file](const std::string& text) { file.append(text); }, sono::sendNotification);

    sono::setLogSink(&log);
    if (!file.open(kDirBase, kLogPath)) // no place to keep the log: nothing is started
    {
        return 1;
    }
    sono::logLine("========================================");
    sono::logLine("Sono %s by diyforfun", SONO_VERSION);
    sono::logLine("by diyforfun: https://diyforfun.cn");

    const int lockFd = open(kLockPath, O_CREAT | O_RDWR, 0644);
    const int status = run(buffer, lockFd);

    sono::setLogSink(nullptr);
    if (lockFd >= 0)
    {
        close(lockFd); // releases the lock
    }
    return status;
}
