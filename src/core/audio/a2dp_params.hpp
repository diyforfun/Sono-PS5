// SPDX-License-Identifier: GPL-3.0-or-later
// The SBC parameters we stream with, chosen from what the device offers.
#pragma once

#include <cstdint>

namespace sono
{

// numbering as libsbc uses it
constexpr std::uint32_t kSbcFreq44100 = 2;
constexpr std::uint32_t kSbcFreq48000 = 3;
constexpr std::uint32_t kSbcModeStereo = 2;
constexpr std::uint32_t kSbcModeJointStereo = 3;

struct A2dpConfig
{
    std::uint32_t rate = 0;    // 48000 or 44100
    std::uint8_t freqMode = 0; // A2DP byte 1: frequency bit | channel mode bit
    std::uint8_t cfg = 0;      // A2DP byte 2: blocks / subbands / allocation
    std::uint8_t poolMin = 0, poolMax = 0;
    std::uint32_t freqCode = 0;   // libsbc frequency code
    std::uint32_t modeCode = 0;   // libsbc channel mode
    std::uint32_t blocks = 0;     // libsbc block code
    std::uint32_t subbands8 = 0;  // 1 = 8 subbands
    std::uint32_t allocation = 0; // libsbc allocation method
    std::uint32_t bitpool = 0;
};

// The sound quality, as the page and the settings file name it: the bitpool
// asked for (the sink's range still limits it). 53 is the highest bitpool of
// the "high quality" joint stereo settings in the A2DP specification.
constexpr int kQualityNormal = 0; // bitpool 40
constexpr int kQualityHigh = 1;   // bitpool 53 (USB adapter)
// The console's chip shares its HCI endpoint with the console and only has 2-5
// ACL buffers, which cannot keep up with the 119-byte frames bitpool 53 makes
// (measured: half the packets get trimmed and the sound breaks up). High on the
// shared chip is capped to a lighter frame that still fits those buffers.
constexpr int kQualityHighShared = 2; // bitpool 46, for the console's chip

// `caps` is the SBC codec element of the device: byte 1 | byte 2 << 8 |
// minimum bitpool << 16 | maximum bitpool << 24. Prefers 48 kHz, joint
// stereo, the longest blocks, 8 subbands, the bitpool of `quality` within the
// device's range. False, with a log line, when the device takes neither 44.1
// nor 48 kHz or no stereo mode.
// `mtu` is the L2CAP payload the sink accepts on the MEDIA channel (0 = no
// limit). The signaling channel's MTU is unrelated: i7S-TWS asks for 192 there
// while its media channel uses the 672-byte default. The console's chip can
// write about 47 ACL packets a second. With 672 bytes only seven 91-byte SBC
// frames fit in a packet, which needs 55 packets/s and cannot keep up; passing
// the media MTU lowers the bitpool just enough for eight frames, i.e. 47/s.
bool chooseA2dpParams(std::uint32_t caps, int quality, A2dpConfig& out, std::uint32_t mtu = 0);

} // namespace sono
