// SPDX-License-Identifier: GPL-3.0-or-later
#include "bt_fixture.hpp"
#include "core/bluetooth/hci_defs.hpp"

using namespace sono;
using namespace sono::testing;
using namespace sono::hci;

namespace
{

InquiryDevice device(std::uint8_t last, const char* name, std::uint32_t cod = 0x240404)
{
    InquiryDevice d;
    d.address = {{last, 0xBB, 0xAA, 0x22, 0x11, 0x00}};
    d.name = name;
    d.classOfDevice = cod;
    return d;
}

} // namespace

TEST_F(BtFixture, ScanFindsDevicesAndStopsWhenTheInquiryEnds)
{
    const auto first = device(0x41, "Creative Pebble");
    controller.inquiryDevices = {first, device(0x42, "Sony SRS")};
    startExternal();

    const auto t0 = clock.nowMs();
    EXPECT_EQ(2, stack.scan(10000));
    EXPECT_LT(clock.nowMs() - t0, 4000u); // ended with the inquiry, not at the timeout
    ASSERT_EQ(2u, stack.devices().size());
    EXPECT_EQ("Creative Pebble", stack.devices()[0].name);
    EXPECT_EQ(-50, stack.devices()[0].rssi);
    EXPECT_EQ(0x240404u, stack.devices()[0].classOfDevice);
    // Kept with the bond: a connected device no longer answers inquiries.
    EXPECT_EQ(0x240404u, bonds.loadClass(first.address));
    EXPECT_TRUE(sink.has("scan: 10 s"));
    EXPECT_TRUE(sink.has("scan: 2 device(s)"));
    EXPECT_TRUE(sink.has("found 00:11:22:AA:BB:41 'Creative Pebble' ("));
    EXPECT_FALSE(controller.sawCommand(kInquiryCancel));
}

TEST_F(BtFixture, ScanIsCancelledAtTheTimeout)
{
    controller.inquiryDurationMs = 60000;
    controller.inquiryDevices = {device(0x41, "Creative")};
    startExternal();
    EXPECT_EQ(1, stack.scan(2000));
    EXPECT_TRUE(controller.sawCommand(kInquiryCancel));
}

TEST_F(BtFixture, TheConsolesChipTurnsBothScansOffForAScan)
{
    controller.inquiryDevices = {device(0x41, "Creative")};
    controller.scanSetting = 3;
    startInternal();
    stack.scan(10000);

    std::vector<int> written;
    for (const SentCommand& c : controller.commands)
    {
        if (c.opcode == kWriteScanEnable)
        {
            written.push_back(c.params[0]);
        }
    }
    EXPECT_EQ((std::vector<int>{0, 3}), written); // the page scan is back after the scan
}

TEST_F(BtFixture, TheEventMaskIsPutBackAgainDuringAQuietScan)
{
    // the console can write its mask again after ours: silence in the scan
    // means it is put back rather than waiting out the whole 30 s
    controller.inquiryDevices = {device(0x41, "Creative")};
    controller.inquiryDurationMs = 8000;
    startInternal();
    stack.scan(10000);
    EXPECT_TRUE(sink.has("event mask was written")) << sink.all();
    EXPECT_GE(controller.countCommand(kSetEventMask), 3) << sink.all(); // the start of the scan and two more
}

TEST_F(BtFixture, ADeviceWithoutANameIsNamedAfterTheScan)
{
    const InquiryDevice xm5 = device(0x41, "");

    controller.inquiryDevices = {xm5};
    controller.remoteNames[xm5.address] = "WH-1000XM5";
    startInternal();
    EXPECT_EQ(1, stack.scan(10000));
    ASSERT_EQ(1u, stack.devices().size());
    EXPECT_EQ("WH-1000XM5", stack.devices()[0].name);
    EXPECT_TRUE(sink.has("is 'WH-1000XM5'"));
}

TEST_F(BtFixture, AnAsyncScanNamesADeviceWithoutWaitingInPoll)
{
    // A device whose EIR carries no name shows as a bare address after an
    // async scan. The name must be fetched over several poll() calls, never
    // with a blocking wait inside tick().
    const auto unnamed = device(0x43, "");
    controller.inquiryDevices = {unnamed};
    controller.remoteNames[unnamed.address] = "NDZ-03-GA";
    controller.inquiryDurationMs = 1000;
    startExternal();
    ASSERT_TRUE(stack.scanAsyncStart(5000)) << sink.all();

    // Collect the inquiry result and its completion.
    for (int i = 0; i < 10 && stack.scanAsyncActive(); i++)
    {
        stack.poll(200);
    }
    ASSERT_FALSE(stack.scanAsyncActive());
    ASSERT_EQ(1u, stack.devices().size());
    EXPECT_TRUE(stack.devices()[0].name.empty());

    // One request goes out per poll; the event comes back on a later poll.
    bool named = false;
    for (int i = 0; i < 12 && !named; i++)
    {
        stack.poll(100);
        named = stack.devices()[0].name == "NDZ-03-GA";
    }
    EXPECT_TRUE(named) << sink.all();
    EXPECT_TRUE(controller.sawCommand(kRemoteNameRequest));
    EXPECT_EQ("NDZ-03-GA", stack.devices()[0].name);
    // The service republishes as soon as the name lands; no extra scan needed.
    EXPECT_TRUE(stack.consumeDevicesDirty());
    EXPECT_FALSE(stack.consumeDevicesDirty());
}

TEST_F(BtFixture, NameRequestsAreHeldBackWhileStreaming)
{
    // The console shares one HCI command slot with us. A Remote Name Request
    // sent in the middle of a stream delays the ACL completion reports, so the
    // media flow drops to half rate and the fifo is trimmed. The names wait.
    const auto unnamed = device(0x43, "");
    controller.inquiryDevices = {unnamed};
    controller.remoteNames[unnamed.address] = "NDZ-03-GA";
    controller.inquiryDurationMs = 1000;
    startExternal();
    ASSERT_TRUE(stack.scanAsyncStart(5000)) << sink.all();
    for (int i = 0; i < 10 && stack.scanAsyncActive(); i++)
    {
        stack.poll(200);
    }
    ASSERT_FALSE(stack.scanAsyncActive());
    ASSERT_EQ(1u, stack.devices().size());
    EXPECT_TRUE(stack.devices()[0].name.empty());

    controller.aclOut.clear();
    const int before = controller.countCommand(kRemoteNameRequest);
    stack.setStreaming(true);
    for (int i = 0; i < 12; i++)
    {
        stack.poll(100);
    }
    EXPECT_EQ(before, controller.countCommand(kRemoteNameRequest));
    EXPECT_TRUE(stack.devices()[0].name.empty());

    // Once the link is idle the queue is picked up again.
    stack.setStreaming(false);
    bool named = false;
    for (int i = 0; i < 12 && !named; i++)
    {
        stack.poll(100);
        named = stack.devices()[0].name == "NDZ-03-GA";
    }
    EXPECT_TRUE(named) << sink.all();
}

TEST_F(BtFixture, ANameThatNeverComesIsCancelled)
{
    const InquiryDevice xm5 = device(0x41, "");

    controller.inquiryDevices = {xm5};
    controller.remoteNames[xm5.address] = "WH-1000XM5";
    controller.nameRequestDelayMs = 10000; // past the wait
    startInternal();
    stack.scan(10000);
    EXPECT_TRUE(controller.sawCommand(kRemoteNameRequestCancel));
    ASSERT_EQ(1u, stack.devices().size());
    EXPECT_TRUE(stack.devices()[0].name.empty());
}

TEST_F(BtFixture, AtMostFourNamesAreFetched)
{
    for (std::uint8_t i = 0; i < 6; i++)
    {
        const InquiryDevice d = device(static_cast<std::uint8_t>(0x41 + i), "");

        controller.inquiryDevices.push_back(d);
        controller.remoteNames[d.address] = "Headset";
    }
    startInternal();
    EXPECT_EQ(6, stack.scan(10000));
    EXPECT_EQ(4, controller.countCommand(kRemoteNameRequest));
}

TEST_F(BtFixture, AScanOnAnAdapterDoesNotTouchItsScanSetting)
{
    controller.inquiryDevices = {device(0x41, "Creative")};
    startExternal();
    stack.scan(10000);
    EXPECT_FALSE(controller.sawCommand(kWriteScanEnable));
}

TEST_F(BtFixture, AScanPutsTheEventMaskBackOnTheConsoleChip)
{
    // the console's stack wrote its own mask: no inquiry results until ours is
    // sent again
    controller.inquiryDevices = {device(0x41, "WH-1000XM5")};
    startInternal();
    controller.loseEventMask();
    EXPECT_EQ(1, stack.scan(10000));
    EXPECT_TRUE(controller.sawCommand(kSetEventMask));
    ASSERT_EQ(1u, stack.devices().size());
    EXPECT_EQ("WH-1000XM5", stack.devices()[0].name);
}

TEST_F(BtFixture, AScanOnAnAdapterDoesNotRewriteTheEventMask)
{
    controller.inquiryDevices = {device(0x41, "Creative")};
    startExternal();
    stack.scan(10000);
    EXPECT_FALSE(controller.sawCommand(kSetEventMask));
}

TEST_F(BtFixture, AnInquiryTheConsoleHoldsIsTriedAgain)
{
    controller.inquiryDevices = {device(0x41, "WH-1000XM5")};
    controller.inquiryBusyTries = 2;
    startInternal();
    EXPECT_EQ(1, stack.scan(10000));
    EXPECT_EQ(3, controller.countCommand(kInquiry));
    EXPECT_EQ(2, sink.count("scan: inquiry refused"));
    ASSERT_EQ(1u, stack.devices().size());
    EXPECT_EQ("WH-1000XM5", stack.devices()[0].name);
}

TEST_F(BtFixture, AnInquiryThatStaysRefusedGivesUp)
{
    controller.inquiryDevices = {device(0x41, "WH-1000XM5")};
    controller.inquiryBusyTries = 20;
    startInternal();
    EXPECT_EQ(0, stack.scan(30000));
    EXPECT_EQ(6, controller.countCommand(kInquiry));
    EXPECT_TRUE(sink.has("scan: the inquiry did not start"));
}

TEST_F(BtFixture, AScanWithoutResultEventsSaysSo)
{
    controller.inquiryDevices = {device(0x41, "WH-1000XM5")};
    controller.failingOpcodes = {kSetEventMask}; // the mask cannot be put back
    startInternal();
    controller.loseEventMask();
    EXPECT_EQ(0, stack.scan(10000));
    EXPECT_TRUE(sink.has("scan: no inquiry result came back"));
}

TEST_F(BtFixture, ANewScanStartsFromAnEmptyList)
{
    controller.inquiryDevices = {device(0x41, "Creative")};
    startExternal();
    stack.scan(10000);
    controller.inquiryDevices = {device(0x42, "Sony")};
    EXPECT_EQ(1, stack.scan(10000));
    EXPECT_EQ("Sony", stack.devices()[0].name);
}

TEST_F(BtFixture, TelevisionsAreMarked)
{
    controller.inquiryDevices = {device(0x41, "Samsung TV", 0x24042c), device(0x42, "Soundbar X"),
                                 device(0x43, "Creative")};
    startExternal();
    stack.scan(10000);

    EXPECT_TRUE(sink.has("'Samsung TV' ("));
    EXPECT_EQ(2, sink.count("[ignored]")); // the TV by class, the soundbar by name
}

TEST_F(BtFixture, DevicesThatAreNotAudioAreSkippedAndLoggedFewTimes)
{
    controller.inquiryDurationMs = 20000;
    for (int i = 0; i < 60; i++)
    {
        controller.inquiryDevices.push_back(device(static_cast<std::uint8_t>(i), "Phone", 0x5a020c));
    }
    controller.inquiryDevices.push_back(device(0xe0, "Creative"));
    startExternal();
    EXPECT_EQ(1, stack.scan(30000));
    EXPECT_EQ(40, sink.count("not audio/video"));
}

TEST_F(BtFixture, AtMostSixteenDevicesAreKept)
{
    controller.inquiryDurationMs = 20000;
    for (int i = 0; i < 20; i++)
    {
        controller.inquiryDevices.push_back(device(static_cast<std::uint8_t>(i + 1), "Speaker"));
    }
    startExternal();
    EXPECT_EQ(16, stack.scan(30000));
}

TEST_F(BtFixture, ANameThatArrivesLaterUpdatesTheEntry)
{
    InquiryDevice d = device(0x41, "");
    controller.inquiryDevices = {d};
    startExternal();
    stack.scan(10000);
    ASSERT_EQ(1u, stack.devices().size());
    EXPECT_TRUE(stack.devices()[0].name.empty());

    // the same device again, now with its name (extended inquiry result)
    Bytes r = {1,    0x41, 0xBB, 0xAA, 0x22, 0x11, 0x00, 1,   0,   0x04, 0x04,
               0x24, 0x34, 0x12, 0xc4, 5,    0x09, 'S',  'o', 'n', 'y'};
    controller.event(0x2f, r);
    stack.poll(10);
    ASSERT_EQ(1u, stack.devices().size());
    EXPECT_EQ("Sony", stack.devices()[0].name);
    EXPECT_EQ(-60, stack.devices()[0].rssi);
}

TEST_F(BtFixture, BondsAreListedPerAdapterAndForgotten)
{
    const BdAddr a{{1, 2, 3, 4, 5, 6}}, b{{6, 5, 4, 3, 2, 1}};
    bonds.put(controller.localAddress, a, 1, "Creative");
    bonds.put(BdAddr{{9, 9, 9, 9, 9, 9}}, b, 2, "Sony"); // another adapter's
    startExternal();

    EXPECT_TRUE(stack.hasBond(a));
    EXPECT_FALSE(stack.hasBond(b));
    ASSERT_EQ(1u, stack.bonds().size());
    EXPECT_EQ("Creative", stack.bonds()[0].name);

    stack.forget(a);
    EXPECT_FALSE(stack.hasBond(a));
    EXPECT_TRUE(sink.has("forgot 06:05:04:03:02:01"));
}

TEST_F(BtFixture, NoBondsAreVisibleBeforeTheAdapterIsKnown)
{
    bonds.put(controller.localAddress, BdAddr{{1, 2, 3, 4, 5, 6}}, 1, "Creative");
    EXPECT_FALSE(stack.hasBond(BdAddr{{1, 2, 3, 4, 5, 6}}));
    EXPECT_TRUE(stack.bonds().empty());
}
