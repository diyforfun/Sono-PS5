// SPDX-License-Identifier: GPL-3.0-or-later
// What Sono remembers between runs, in one small text file of `key=value`
// lines:
//   autostart=1          open the radio when Sono starts
//   adapter=0a12:0001    the USB adapter to open then (vendor:product, in hex)
//   quality=0            the sound quality: 0 normal, 1 high (the bitpool, see a2dp_params.hpp)
//   network=lan          who can open the web page: "lan" anyone on the network, "local" only this console
//   lastpeer=AA:BB:...   the paired device that was last connected, paged again when the radio opens
// A missing or damaged file gives the defaults; unknown lines are ignored.
#pragma once

#include <cstdint>
#include <string>

namespace sono
{

struct Settings
{
    bool autostart = false;
    std::uint16_t vid = 0, pid = 0; // the adapter; 0:0 when none is saved
    int quality = 0;
    bool localOnly = false;
    // The last device that streamed, as text: "AA:BB:CC:DD:EE:FF". Empty when
    // nothing has been connected yet. Used to page it again on the next run.
    std::string lastPeer;
};

class SettingsFile final
{
  public:
    explicit SettingsFile(std::string path) : m_path(std::move(path))
    {
    }

    Settings load() const;
    // False when the file could not be written.
    bool save(const Settings& settings) const;

  private:
    std::string m_path;
};

} // namespace sono
