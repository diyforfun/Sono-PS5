// SPDX-License-Identifier: GPL-3.0-or-later
#include "core/audio/a2dp_params.hpp"

#include "core/audio/rtp.hpp"
#include "core/ports/log.hpp"

namespace sono
{

bool chooseA2dpParams(std::uint32_t caps, int quality, A2dpConfig& c, std::uint32_t mtu)
{
    c = A2dpConfig{};

    // sampling frequency: prefer 48 kHz
    if (caps & 0x10)
    {
        c.rate = 48000;
        c.freqCode = kSbcFreq48000;
        c.freqMode = 0x10;
    }
    else if (caps & 0x20)
    {
        c.rate = 44100;
        c.freqCode = kSbcFreq44100;
        c.freqMode = 0x20;
    }
    else
    {
        logLine("sbc: the device takes neither 44.1 nor 48 kHz");
        return false;
    }
    // channel mode: prefer joint stereo
    if (caps & 0x01)
    {
        c.modeCode = kSbcModeJointStereo;
        c.freqMode |= 0x01;
    }
    else if (caps & 0x02)
    {
        c.modeCode = kSbcModeStereo;
        c.freqMode |= 0x02;
    }
    else
    {
        logLine("sbc: the device takes no stereo mode");
        return false;
    }
    // The device's second byte: block length in bits 7..4 (one bit each, the
    // longest offered is taken), subbands in bits 3..2 (8 = 0x04, 4 = 0x08) and
    // allocation in bits 1..0 (loudness = 0x01, SNR = 0x02).
    if ((caps >> 8) & 0x10)
    {
        c.blocks = 3; // 16
        c.cfg = 0x10;
    }
    else if ((caps >> 8) & 0x20)
    {
        c.blocks = 2; // 12
        c.cfg = 0x20;
    }
    else if ((caps >> 8) & 0x40)
    {
        c.blocks = 1; // 8
        c.cfg = 0x40;
    }
    else
    {
        c.blocks = 0; // 4
        c.cfg = 0x80;
    }
    c.subbands8 = ((caps >> 8) & 0x04) >> 2; // 8 subbands when offered
    c.allocation = ((caps >> 8) & 1) ^ 1;    // libsbc: 0 = loudness, 1 = SNR; loudness when offered
    // the low nibble of the answer: 0x04 + 0x02 (8 subbands, SNR), changed to
    // 4 subbands (+4) and to loudness (-1) where those are what is chosen
    c.cfg = static_cast<std::uint8_t>(c.cfg + 6 + (((caps >> 8) & 4) ? 0 : 4) - ((caps >> 8) & 1));
    // bitpool: the one of the quality, clamped to the sink's range. On the
    // console's chip a High request is held at 46: with 53 the 119-byte frames
    // need more ACL credits than the shared controller has, and the stream
    // drops to half rate with heavy trimming (measured on i7S-TWS and
    // mblue AURA 3). The caller passes kQualityHighShared there.
    const std::uint32_t wanted = quality == kQualityHigh ? 53 : quality == kQualityHighShared ? 46 : 40;

    c.poolMin = static_cast<std::uint8_t>(caps >> 16);
    c.poolMax = static_cast<std::uint8_t>(caps >> 24);
    c.bitpool = wanted;
    if (c.poolMax < wanted)
    {
        c.bitpool = c.poolMax;
    }
    if (c.bitpool <= c.poolMin)
    {
        c.bitpool = c.poolMin;
    }
    // The streamer packs at most eight frames per packet. On a sink with the
    // L2CAP default MTU an SBC frame of 91 bytes fits only seven times, and
    // seven frames are 19 ms of audio: the console's chip would have to write
    // 55 packets/s, which it cannot. Step the bitpool down until eight frames
    // fit (81 bytes at bitpool 34 with 48 kHz joint stereo), giving 47/s.
    if (mtu != 0)
    {
        const int payload = static_cast<int>(mtu) - kMediaHeaderBytes;
        const int blocks = 4 + 4 * static_cast<int>(c.blocks);
        const int subbands = c.subbands8 ? 8 : 4;
        const int joint = c.modeCode == kSbcModeJointStereo ? subbands : 0;
        const auto frameLength = [blocks, subbands, joint](int bitpool) {
            return 4 + (4 * subbands * 2) / 8 + (joint + blocks * bitpool + 7) / 8;
        };
        while (c.bitpool > c.poolMin && frameLength(static_cast<int>(c.bitpool)) * 8 > payload)
        {
            c.bitpool--;
        }
        // SBC needs a bitpool of at least 2 x subbands for a stereo stream (16
        // with eight subbands). Fitting eight frames by going below that makes
        // a 21-byte frame that sounds like hiss, so stop there even if the
        // packet then holds fewer frames.
        const int stereo = c.modeCode == kSbcModeJointStereo || c.modeCode == kSbcModeStereo;
        const int minPool = stereo ? 2 * subbands : 2;
        if (static_cast<int>(c.bitpool) < minPool)
        {
            c.bitpool = static_cast<std::uint8_t>(minPool < static_cast<int>(c.poolMax) ? minPool : c.poolMax);
        }
    }
    return true;
}

} // namespace sono
