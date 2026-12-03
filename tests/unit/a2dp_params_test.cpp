// SPDX-License-Identifier: GPL-3.0-or-later
#include <gtest/gtest.h>

#include "capture_sink.hpp"
#include "core/audio/a2dp_params.hpp"

using namespace sono;

namespace
{
constexpr std::uint32_t caps(std::uint8_t b1, std::uint8_t b2, std::uint8_t lo, std::uint8_t hi)
{
    return b1 | b2 << 8 | static_cast<std::uint32_t>(lo) << 16 | static_cast<std::uint32_t>(hi) << 24;
}
} // namespace

TEST(A2dpParams, TheSpeakerThatTakesEverything)
{
    A2dpConfig c;
    ASSERT_TRUE(chooseA2dpParams(caps(0xff, 0xff, 2, 53), kQualityNormal, c)); // what the Creative and the Sony offer
    EXPECT_EQ(48000u, c.rate);
    EXPECT_EQ(kSbcFreq48000, c.freqCode);
    EXPECT_EQ(kSbcModeJointStereo, c.modeCode);
    EXPECT_EQ(3u, c.blocks); // 16 blocks
    EXPECT_EQ(1u, c.subbands8);
    EXPECT_EQ(0u, c.allocation); // loudness
    EXPECT_EQ(40u, c.bitpool);
    EXPECT_EQ(0x11, c.freqMode); // 48 kHz | joint stereo
    EXPECT_EQ(0x15, c.cfg);      // 16 blocks, 8 subbands, loudness
    EXPECT_EQ(2, c.poolMin);
    EXPECT_EQ(53, c.poolMax);
}

TEST(A2dpParams, Only44100AndStereo)
{
    A2dpConfig c;
    ASSERT_TRUE(
        chooseA2dpParams(caps(0x22, 0x15, 2, 53), kQualityNormal, c)); // the headset configuration seen in the logs
    EXPECT_EQ(44100u, c.rate);
    EXPECT_EQ(kSbcFreq44100, c.freqCode);
    EXPECT_EQ(kSbcModeStereo, c.modeCode);
    EXPECT_EQ(0x22, c.freqMode);
}

TEST(A2dpParams, BitpoolIsClampedToTheDevicesRange)
{
    A2dpConfig c;
    ASSERT_TRUE(chooseA2dpParams(caps(0x11, 0x15, 2, 32), kQualityNormal, c));
    EXPECT_EQ(32u, c.bitpool); // the maximum is below 40
    ASSERT_TRUE(chooseA2dpParams(caps(0x11, 0x15, 45, 60), kQualityNormal, c));
    EXPECT_EQ(45u, c.bitpool); // the minimum is above 40
}

TEST(A2dpParams, ASmallMtuLowersTheBitpoolUntilEightFramesFit)
{
    A2dpConfig c;
    // i7S-TWS: 48 kHz joint stereo, bitpool up to 39, L2CAP default 672.
    // 91-byte frames fit only seven times (7 x 128 samples = 55 packets/s),
    // which the console's shared HCI cannot write. 81-byte frames at bitpool
    // 34 fit eight times, i.e. 47 packets/s.
    ASSERT_TRUE(chooseA2dpParams(caps(0x11, 0x15, 2, 39), kQualityNormal, c, 672));
    EXPECT_EQ(34u, c.bitpool);

    // A genuinely tiny media channel must not turn the stream into hiss by
    // dropping to the device's minimum of 2; SBC needs 2 x 8 subbands.
    ASSERT_TRUE(chooseA2dpParams(caps(0x11, 0x15, 2, 39), kQualityNormal, c, 192));
    EXPECT_EQ(16u, c.bitpool);
}

TEST(A2dpParams, ALargeMtuKeepsTheRequestedBitpool)
{
    A2dpConfig c;
    ASSERT_TRUE(chooseA2dpParams(caps(0xff, 0xff, 2, 53), kQualityNormal, c, 1021));
    EXPECT_EQ(40u, c.bitpool); // NDZ-03-GA: 93-byte frames, eight per packet
}

TEST(A2dpParams, HighQualityAsksForBitpool53WithinTheDevicesRange)
{
    A2dpConfig c;
    ASSERT_TRUE(chooseA2dpParams(caps(0xff, 0xff, 2, 53), kQualityHigh, c)); // the Creative and the Sony
    EXPECT_EQ(53u, c.bitpool);
    ASSERT_TRUE(chooseA2dpParams(caps(0xff, 0xff, 2, 64), kQualityHigh, c));
    EXPECT_EQ(53u, c.bitpool); // 53 is the high setting, not the sink's maximum
    ASSERT_TRUE(chooseA2dpParams(caps(0x3f, 0xf7, 2, 39), kQualityHigh, c)); // the Redmi Buds
    EXPECT_EQ(39u, c.bitpool);
    ASSERT_TRUE(chooseA2dpParams(caps(0xff, 0xff, 54, 64), kQualityHigh, c));
    EXPECT_EQ(54u, c.bitpool); // the minimum is above 53
}

TEST(A2dpParams, HighOnTheSharedChipIsCappedBelowTheFullBitpool)
{
    A2dpConfig c;
    // The console's chip has only 2-5 ACL buffers; bitpool 53 drops half the
    // packets there, so High is held at 46, still inside the device's range.
    ASSERT_TRUE(chooseA2dpParams(caps(0xff, 0xff, 2, 53), kQualityHighShared, c));
    EXPECT_EQ(46u, c.bitpool);
    ASSERT_TRUE(chooseA2dpParams(caps(0xff, 0xff, 2, 64), kQualityHighShared, c));
    EXPECT_EQ(46u, c.bitpool);
    // A sink that cannot do 46 is clamped to its own maximum.
    ASSERT_TRUE(chooseA2dpParams(caps(0x3f, 0xf7, 2, 39), kQualityHighShared, c));
    EXPECT_EQ(39u, c.bitpool);
    ASSERT_TRUE(chooseA2dpParams(caps(0xff, 0xff, 45, 60), kQualityHighShared, c));
    EXPECT_EQ(46u, c.bitpool);
    // The USB adapter is unaffected: High still asks for 53.
    ASSERT_TRUE(chooseA2dpParams(caps(0xff, 0xff, 2, 64), kQualityHigh, c));
    EXPECT_EQ(53u, c.bitpool);
}

TEST(A2dpParams, NormalQualityKeepsBitpool40)
{
    A2dpConfig c;
    ASSERT_TRUE(chooseA2dpParams(caps(0xff, 0xff, 2, 64), kQualityNormal, c));
    EXPECT_EQ(40u, c.bitpool);
    ASSERT_TRUE(chooseA2dpParams(caps(0xff, 0xff, 2, 53), 7, c));
    EXPECT_EQ(40u, c.bitpool); // anything but "high" is normal
}

TEST(A2dpParams, BlockLengthFollowsWhatIsOffered)
{
    A2dpConfig c;
    ASSERT_TRUE(chooseA2dpParams(caps(0x11, 0x40 | 0x04 | 0x01, 2, 53), kQualityNormal, c)); // 8 blocks only
    EXPECT_EQ(1u, c.blocks);
    ASSERT_TRUE(chooseA2dpParams(caps(0x11, 0x80, 2, 53), kQualityNormal, c)); // 4 blocks only
    EXPECT_EQ(0u, c.blocks);
    EXPECT_EQ(0u, c.subbands8); // no 8 subbands offered
}

TEST(A2dpParams, RefusesWhatItCannotDo)
{
    sono::testing::CaptureSink sink;
    A2dpConfig c;
    EXPECT_FALSE(chooseA2dpParams(caps(0x01, 0x15, 2, 53), kQualityNormal, c)); // neither 44.1 nor 48 kHz
    EXPECT_TRUE(sink.has("neither 44.1 nor 48 kHz"));
    EXPECT_FALSE(chooseA2dpParams(caps(0x10, 0x15, 2, 53), kQualityNormal, c)); // no stereo mode
    EXPECT_TRUE(sink.has("no stereo mode"));
}
