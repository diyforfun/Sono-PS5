// SPDX-License-Identifier: GPL-3.0-or-later
// In-memory versions of the bond store and the USB directory.
#pragma once

#include <map>
#include <mutex>
#include <string>
#include <vector>

#include "core/ports/bond_store.hpp"
#include "core/ports/firmware_store.hpp"
#include "core/ports/usb_directory.hpp"

namespace sono::testing
{

class FakeBondStore final : public IBondStore
{
  public:
    bool hasKey(const BdAddr& local, const BdAddr& peer) override
    {
        return m_keys.count({local, peer}) != 0;
    }
    bool loadKey(const BdAddr& local, const BdAddr& peer, BondKey& out) override
    {
        auto it = m_keys.find({local, peer});
        if (it == m_keys.end())
        {
            return false;
        }
        out = it->second;
        return true;
    }
    bool saveKey(const BdAddr& local, const BondKey& key) override
    {
        if (failWrites)
        {
            return false;
        }
        m_keys[{local, key.peer}] = key;
        return true;
    }
    void removeKey(const BdAddr& local, const BdAddr& peer) override
    {
        m_keys.erase({local, peer});
    }

    std::string loadName(const BdAddr& peer) override
    {
        auto it = m_names.find(peer);
        return it == m_names.end() ? std::string() : it->second;
    }
    void saveName(const BdAddr& peer, const std::string& name) override
    {
        m_names[peer] = name;
    }
    std::uint32_t loadClass(const BdAddr& peer) override
    {
        auto it = m_classes.find(peer);
        return it == m_classes.end() ? 0 : it->second;
    }
    void saveClass(const BdAddr& peer, std::uint32_t classOfDevice) override
    {
        m_classes[peer] = classOfDevice;
    }

    std::vector<BondEntry> list(const BdAddr& local) override
    {
        std::vector<BondEntry> out;
        for (const auto& [k, v] : m_keys)
        {
            if (k.first == local)
            {
                BondEntry entry;
                entry.peer = k.second;
                entry.name = loadName(k.second);
                entry.classOfDevice = loadClass(k.second);
                out.push_back(entry);
            }
        }
        return out;
    }
    void forget(const BdAddr& peer) override
    {
        for (auto it = m_keys.begin(); it != m_keys.end();)
        {
            it = it->first.second == peer ? m_keys.erase(it) : std::next(it);
        }
        m_names.erase(peer);
        m_classes.erase(peer);
    }

    // for tests
    void put(const BdAddr& local, const BdAddr& peer, std::uint8_t fill = 0x5a, const char* name = "",
             std::uint32_t classOfDevice = 0)
    {
        BondKey k;
        k.have = true;
        k.peer = peer;
        k.key.fill(fill);
        k.type = 4;
        m_keys[{local, peer}] = k;
        if (*name)
        {
            m_names[peer] = name;
        }
        if (classOfDevice != 0)
        {
            m_classes[peer] = classOfDevice;
        }
    }
    std::size_t keyCount() const
    {
        return m_keys.size();
    }
    bool failWrites = false;

  private:
    std::map<std::pair<BdAddr, BdAddr>, BondKey> m_keys;
    std::map<BdAddr, std::string> m_names;
    std::map<BdAddr, std::uint32_t> m_classes;
};

class FakeUsbDirectory final : public IUsbDirectory
{
  public:
    const char* internalNode() const override
    {
        return "ugen0.2";
    }
    std::vector<UsbDevice> adapters() override
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        return devices;
    }
    bool nodeInfo(const char* node, UsbDevice& out) override
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        for (const UsbDevice& d : devices)
        {
            if (d.node == node)
            {
                out = d;
                return true;
            }
        }
        return false;
    }
    // For tests that plug an adapter in while the service is running.
    void setDevices(std::vector<UsbDevice> d)
    {
        std::lock_guard<std::mutex> lock(m_mutex);
        devices = std::move(d);
    }
    bool discoverLayout(const char* node, HciLayout& out) override
    {
        auto it = layouts.find(node);
        if (it == layouts.end())
        {
            return false;
        }
        out = it->second;
        return true;
    }

    std::vector<UsbDevice> devices;
    std::map<std::string, HciLayout> layouts;

  private:
    std::mutex m_mutex;
};

class FakeFirmwareStore final : public IFirmwareStore
{
  public:
    bool read(const std::string& name, std::vector<std::uint8_t>& out) override
    {
        auto it = files.find(name);

        if (it == files.end())
        {
            out.clear();
            return false;
        }
        out = it->second;
        return true;
    }

    std::string location() const override
    {
        return "/data/sono/firmware";
    }

    std::map<std::string, std::vector<std::uint8_t>> files;
};

} // namespace sono::testing
