/*
 * Copyright (C) 2026 DiamaneOS
 *
 * Licensed under the Apache License, Version 2.0 (the "License");
 * you may not use this file except in compliance with the License.
 * You may obtain a copy of the License at
 *
 *      http://www.apache.org/licenses/LICENSE-2.0
 *
 * Unless required by applicable law or agreed to in writing, software
 * distributed under the License is distributed on an "AS IS" BASIS,
 * WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
 * See the License for the specific language governing permissions and
 * limitations under the License.
 */

#include <gtest/gtest.h>

#include <map>
#include <string>

#include "../fs/Fsvm.h"
#include "../fs/FsvmRoom.h"

namespace android {
namespace vold {
namespace fsvm {

namespace {

constexpr uint64_t kMiB = 1ULL << 20;
constexpr uint64_t kExtra = 10;

/* The pool's counters as the kernel shows them, set by each test. */
struct Pool {
    std::map<std::string, uint64_t> v;
    Room room{[this](const char* name, uint64_t* value) {
                  auto it = v.find(name);
                  if (it == v.end()) return false;
                  *value = it->second;
                  return true;
              },
              kExtra};

    /* The boot pool with `freeMiB` free, and what all VMs hold of both budgets. */
    Pool(uint64_t freeMiB, uint64_t pieces, uint64_t l3) {
        v["free_bytes"] = freeMiB * kMiB;
        v["reserved_bytes"] = 298 * kMiB;
        v["vm_pieces"] = pieces;
        v["vm_pieces_max"] = 10000;
        v["vm_l3_tables"] = l3;
        v["vm_l3_max"] = 1800;
    }
    bool For(uint64_t mib, int64_t atMs) {
        std::string why;
        return room.For(mib, atMs, &why);
    }
};

}  // namespace

// The pool decides first: room for the VM and its firmware region and bounce buffers beyond what the decode service's
// VM keeps.
TEST(FsvmRoomTest, PoolRoomAdmits) {
    Pool p(298 + 96 + kExtra, 9999, 1799);
    EXPECT_TRUE(p.For(96, 0));
    EXPECT_FALSE(Pool(298 + 96 + kExtra - 1, 10000, 1799).For(96, 0));
    p.v["free_bytes"] = (298 + 96 + kExtra - 1) * kMiB;
    // Not full: ordinary memory is tried, the kernel decides with the real counts.
    EXPECT_TRUE(p.For(96, 0));
}

TEST(FsvmRoomTest, FullBudgetsRefuse) {
    EXPECT_FALSE(Pool(0, 10000, 0).For(64, 0));
    EXPECT_FALSE(Pool(0, 0, 1800).For(64, 0));
    EXPECT_TRUE(Pool(0, 9999, 1799).For(64, 0));
    // A kernel without the counters leaves the decision to the start.
    Pool p(0, 10000, 1800);
    p.v.erase("vm_pieces");
    p.v.erase("vm_l3_tables");
    EXPECT_TRUE(p.For(64, 0));
}

// H2: a drive refused for room waits. Without it, vold asks again every 10 s (the poller of DiskFsvm.cpp), and each
// ask remakes the volume and has the kernel allocate, zero and compact the VM's memory before it refuses again.
TEST(FsvmRoomTest, RefusedDriveWaitsForRoom) {
    // The state of many-vms.md: the pool full, both budgets below their limits, the VM refused by the kernel.
    Pool p(0, 9487, 1399);
    EXPECT_TRUE(p.For(96, 0));
    p.room.Refused(1000);

    int asks = 0;
    for (int64_t t = 1000; t < 1000 + 4 * 60 * 1000; t += 10 * 1000) {
        if (p.For(96, t)) asks++;
    }
    EXPECT_EQ(0, asks);
    // The same for a VM of any size and for the largest.
    EXPECT_FALSE(p.For(64, 1000 + 20 * 1000));
    EXPECT_FALSE(p.For(204, 1000 + 20 * 1000));
}

// A VM that gave pieces back, or stage-2 L3 tables, lets the next try through, once.
TEST(FsvmRoomTest, AVmGivingBackLetsTheNextTryThrough) {
    Pool p(0, 9487, 1399);
    p.room.Refused(0);
    EXPECT_FALSE(p.For(96, 10000));
    p.v["vm_pieces"] = 9486;
    EXPECT_TRUE(p.For(96, 20000));
    // The try is made and refused again: the new counts stand.
    p.room.Refused(21000);
    EXPECT_FALSE(p.For(96, 31000));
    p.v["vm_pieces"] = 9487;
    p.v["vm_l3_tables"] = 1398;
    EXPECT_TRUE(p.For(96, 41000));
    // A VM that started meanwhile and raised the counts does not hold a try back that was let through.
    p.v["vm_l3_tables"] = 1399;
    EXPECT_TRUE(p.For(96, 51000));
}

// The pool has room again (a VM of the pool ended): the next try goes through whatever the counts.
TEST(FsvmRoomTest, PoolRoomEndsTheWait) {
    Pool p(0, 9487, 1399);
    p.room.Refused(0);
    EXPECT_FALSE(p.For(96, 10000));
    p.v["free_bytes"] = (298 + 96 + kExtra) * kMiB;
    EXPECT_TRUE(p.For(96, 20000));
    p.v["free_bytes"] = 0;
    // The refusal was forgotten with that try.
    EXPECT_TRUE(p.For(96, 30000));
}

// Raising either budget ceiling above what held at refusal time gives more room and clears the wait.
TEST(FsvmRoomTest, RaisedBudgetClearsRefusal) {
    Pool p(0, 9, 12);
    p.v["vm_pieces_max"] = 11;
    p.room.Refused(0);
    EXPECT_FALSE(p.For(96, 10000));
    p.v["vm_pieces_max"] = 10000;
    EXPECT_TRUE(p.For(96, 20000));

    Pool q(0, 9, 12);
    q.v["vm_l3_max"] = 15;
    q.room.Refused(0);
    EXPECT_FALSE(q.For(96, 10000));
    q.v["vm_l3_max"] = 1800;
    EXPECT_TRUE(q.For(96, 20000));
}

// A refusal that no counter explains (no memory at all, the counts low) is tried again after a while, not never.
TEST(FsvmRoomTest, TheWaitEnds) {
    Pool p(0, 3, 0);
    p.room.Refused(0);
    EXPECT_FALSE(p.For(96, kRefusedWaitMs - 1));
    EXPECT_TRUE(p.For(96, kRefusedWaitMs));
    // Kernels without the counters: the time alone.
    Pool q(0, 0, 0);
    q.v.erase("vm_pieces");
    q.v.erase("vm_l3_tables");
    q.room.Refused(0);
    EXPECT_FALSE(q.For(96, 1000));
    EXPECT_TRUE(q.For(96, kRefusedWaitMs));
}

// Drive, OBB image and repair: the drive's VM was refused, an OBB image's VM stops for it and gives pieces back, and
// the drive's retry goes through. Until then no VM of vold's starts, an OBB image's last of all.
TEST(FsvmRoomTest, DriveRefusedThenObbStopsThenDriveRetryGoesThrough) {
    Pool p(0, 9487, 1399);
    // The drive's VM of 96 MiB is refused and its refusal is recorded before the OBB image's VM stops.
    p.room.Refused(0);
    EXPECT_FALSE(p.For(64, 1000));   // an OBB image's VM
    EXPECT_FALSE(p.For(204, 1000));  // a repair's largest VM
    // The OBB image's VM ended and gave 700 pieces and 120 tables back.
    p.v["vm_pieces"] = 8787;
    p.v["vm_l3_tables"] = 1279;
    EXPECT_TRUE(p.For(96, 2000));
}

TEST(FsvmRoomTest, RepairLargerWaitsForRoomAndStopsAnObbImage) {
    int stops = 0, pauses = 0, runs = 0;
    bool room = false;
    RepairHooks h;
    h.run = [&](bool largest, int* rc) {
        runs++;
        EXPECT_TRUE(largest);
        *rc = 0;
        return true;
    };
    h.room = [&](bool) { return room; };
    h.stopObb = [&] { stops++; };
    h.pause = [&] {
        pauses++;
        room = pauses == 3;
    };
    int rc = -1;
    EXPECT_TRUE(RepairWithRoom(kExitRepairLarger, 30, h, &rc));
    EXPECT_EQ(0, rc);
    EXPECT_EQ(1, runs);
    // The wait stopped an OBB image's VM first, not only waited, and waited for the room it gave.
    EXPECT_EQ(1, stops);
    EXPECT_EQ(3, pauses);
}

TEST(FsvmRoomTest, RepairLargerWithRoomStartsAtOnce) {
    int stops = 0, pauses = 0, runs = 0;
    RepairHooks h;
    h.run = [&](bool largest, int* rc) {
        runs++;
        EXPECT_TRUE(largest);
        *rc = 0;
        return true;
    };
    h.room = [](bool) { return true; };
    h.stopObb = [&] { stops++; };
    h.pause = [&] { pauses++; };
    int rc = -1;
    EXPECT_TRUE(RepairWithRoom(kExitRepairLarger, 30, h, &rc));
    EXPECT_EQ(0, rc);
    EXPECT_EQ(1, runs);
    EXPECT_EQ(0, stops);
    EXPECT_EQ(0, pauses);
}

// M1: the 204 MiB repair VM refused for room is not the end of the volume. An OBB image's VM stops, the repair waits
// for room and starts again, within 30 s.
TEST(FsvmRoomTest, RepairRefusedForRoomIsTriedAgain) {
    int stops = 0, pauses = 0, runs = 0;
    RepairHooks h;
    h.run = [&](bool largest, int* rc) {
        runs++;
        EXPECT_TRUE(largest);
        *rc = runs < 3 ? kExitNoRoom : 0;
        return true;
    };
    h.room = [](bool) { return true; };
    h.stopObb = [&] { stops++; };
    h.pause = [&] { pauses++; };
    int rc = -1;
    // The repair's first run was too small, its second run (the largest) was refused twice, and then it ran.
    EXPECT_TRUE(RepairWithRoom(kExitRepairLarger, 30, h, &rc));
    EXPECT_EQ(0, rc);
    EXPECT_EQ(3, runs);
    EXPECT_EQ(2, stops);
    EXPECT_EQ(2, pauses);
}

// A repair refused for room in its first VM is tried in that size again, never in the largest.
TEST(FsvmRoomTest, FirstRepairVmRefusedForRoomIsTriedInTheSameSize) {
    int runs = 0;
    RepairHooks h;
    h.run = [&](bool largest, int* rc) {
        runs++;
        EXPECT_FALSE(largest);
        *rc = 0;
        return true;
    };
    h.room = [](bool largest) {
        EXPECT_FALSE(largest);
        return true;
    };
    h.stopObb = [] {};
    h.pause = [] {};
    int rc = -1;
    EXPECT_TRUE(RepairWithRoom(kExitNoRoom, 30, h, &rc));
    EXPECT_EQ(0, rc);
    EXPECT_EQ(1, runs);
}

// A VM that is refused every time ends the tries within the 30 s, and the volume stays read-only as before.
TEST(FsvmRoomTest, RepairRefusedForGoodEndsWithinTheBudget) {
    int stops = 0, pauses = 0, runs = 0;
    RepairHooks h;
    h.run = [&](bool, int* rc) {
        runs++;
        *rc = kExitNoRoom;
        return true;
    };
    h.room = [](bool) { return true; };
    h.stopObb = [&] { stops++; };
    h.pause = [&] { pauses++; };
    int rc = -1;
    EXPECT_TRUE(RepairWithRoom(kExitNoRoom, 30, h, &rc));
    EXPECT_EQ(kExitNoRoom, rc);
    EXPECT_EQ(30, pauses);
    EXPECT_EQ(30, runs);
    EXPECT_EQ(30, stops);
}

TEST(FsvmRoomTest, RepairEndsAsBeforeForEveryOtherStatus) {
    for (int first : {0, 1, 3, -1}) {
        RepairHooks h;
        h.run = [](bool, int*) {
            ADD_FAILURE() << "no new try";
            return true;
        };
        h.room = [](bool) { return true; };
        h.stopObb = [] { ADD_FAILURE(); };
        h.pause = [] { ADD_FAILURE(); };
        int rc = -2;
        EXPECT_TRUE(RepairWithRoom(first, 30, h, &rc));
        EXPECT_EQ(first, rc);
    }
    // The largest VM that again finds its check too small is done.
    int runs = 0;
    RepairHooks h;
    h.run = [&](bool, int* rc) {
        runs++;
        *rc = kExitRepairLarger;
        return true;
    };
    h.room = [](bool) { return true; };
    h.stopObb = [] {};
    h.pause = [] {};
    int rc = 0;
    EXPECT_TRUE(RepairWithRoom(kExitRepairLarger, 30, h, &rc));
    EXPECT_EQ(1, runs);
    EXPECT_EQ(kExitRepairLarger, rc);
}

// A volume that went away, or a repair that did not start, leaves nothing to end.
TEST(FsvmRoomTest, RepairGoneStopsTheTries) {
    RepairHooks h;
    h.run = [](bool, int*) { return false; };
    h.room = [](bool) { return true; };
    h.stopObb = [] {};
    h.pause = [] {};
    int rc = 0;
    EXPECT_FALSE(RepairWithRoom(kExitRepairLarger, 30, h, &rc));
}

}  // namespace fsvm
}  // namespace vold
}  // namespace android
