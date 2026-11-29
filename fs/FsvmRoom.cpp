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

#include "FsvmRoom.h"

#include "Fsvm.h"

namespace android {
namespace vold {
namespace fsvm {

bool Room::For(uint64_t mib, int64_t nowMs, std::string* why) {
    uint64_t freeBytes = 0, reserved = 0, pieces = 0, max = 0, l3 = 0, l3Max = 0;
    const bool pool = mRead("free_bytes", &freeBytes);
    // The room the pool keeps for the decode service's VM while that VM is not in it (kernel reserved_bytes).
    mRead("reserved_bytes", &reserved);
    freeBytes = freeBytes > reserved ? freeBytes - reserved : 0;
    const std::string needed = std::to_string(mib + mExtraMiB);
    std::lock_guard<std::mutex> lock(mLock);
    if (pool && freeBytes >= (mib + mExtraMiB) << 20) {
        mRefused = false;
        return true;
    }
    const bool havePieces = mRead("vm_pieces", &pieces) && mRead("vm_pieces_max", &max);
    const bool haveL3 = mRead("vm_l3_tables", &l3) && mRead("vm_l3_max", &l3Max);
    if (havePieces && pieces >= max) {
        *why = "the pool has " + std::to_string(freeBytes >> 20) + " MiB free of " + needed +
               " MiB needed, and all VMs hold " + std::to_string(pieces) + " of " + std::to_string(max) + " pieces";
        return false;
    }
    if (haveL3 && l3 >= l3Max) {
        *why = "the pool has " + std::to_string(freeBytes >> 20) + " MiB free of " + needed +
               " MiB needed, and all VMs hold " + std::to_string(l3) + " of " + std::to_string(l3Max) +
               " stage-2 L3 tables";
        return false;
    }
    if (mRefused) {
        const bool gaveBack = (havePieces && (pieces < mPieces || max > mPiecesMax)) ||
                              (haveL3 && (l3 < mL3 || l3Max > mL3Max));
        const int64_t waited = nowMs - mAtMs;
        if (!gaveBack && waited < kRefusedWaitMs) {
            *why = "the pool has " + std::to_string(freeBytes >> 20) + " MiB free of " + needed +
                   " MiB needed, and a VM was refused for room " + std::to_string(waited / 1000) +
                   " s ago with no VM giving anything back since";
            return false;
        }
        mRefused = false;
    }
    return true;
}

void Room::Refused(int64_t nowMs) {
    uint64_t pieces = 0, max = 0, l3 = 0, l3Max = 0;
    const bool havePieces = mRead("vm_pieces", &pieces) && mRead("vm_pieces_max", &max);
    const bool haveL3 = mRead("vm_l3_tables", &l3) && mRead("vm_l3_max", &l3Max);
    std::lock_guard<std::mutex> lock(mLock);
    mRefused = true;
    // Without a counter nothing can show a VM giving back or a budget opening: only the time does.
    mPieces = havePieces ? pieces : 0;
    mPiecesMax = havePieces ? max : std::numeric_limits<uint64_t>::max();
    mL3 = haveL3 ? l3 : 0;
    mL3Max = haveL3 ? l3Max : std::numeric_limits<uint64_t>::max();
    mAtMs = nowMs;
}

bool RepairWithRoom(int firstRc, int waits, const RepairHooks& hooks, int* rc) {
    int waited = 0;
    bool largest = false;
    *rc = firstRc;
    for (;;) {
        bool refused = false;
        if (*rc == kExitRepairLarger && !largest) {
            largest = true;
        } else if (*rc == kExitNoRoom && waited < waits) {
            refused = true;
        } else {
            return true;
        }
        // An OBB image's VM stops for a drive's repair, at once when the VM was refused, else when there is no room.
        if (refused || !hooks.room(largest)) hooks.stopObb();
        if (refused) {
            hooks.pause();
            waited++;
        }
        while (waited < waits && !hooks.room(largest)) {
            hooks.pause();
            waited++;
        }
        if (!hooks.run(largest, rc)) return false;
    }
}

}  // namespace fsvm
}  // namespace vold
}  // namespace android
