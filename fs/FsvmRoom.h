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

#ifndef ANDROID_VOLD_FSVM_ROOM_H
#define ANDROID_VOLD_FSVM_ROOM_H

#include <stdint.h>

#include <functional>
#include <limits>
#include <mutex>
#include <string>
#include <utility>

namespace android {
namespace vold {
namespace fsvm {

/* One value of the VM memory pool's counters (/sys/class/misc/gunyah_vm_pool/<name>), false when the kernel has none. */
using PoolReader = std::function<bool(const char* name, uint64_t* value)>;

/*
 * After a VM was refused for room, a VM of vold's waits for something to change: no new attempt before a VM gave
 * pieces or stage-2 L3 tables back, the pool has room, or this long passed. Memory that became free without a VM
 * ending, or a refusal for lack of memory with the counters low, is tried again then.
 */
static constexpr int64_t kRefusedWaitMs = 5 * 60 * 1000;

/*
 * Room for a protected VM (Fsvm.cpp RoomFor): room in the pool, or else ordinary memory while the kernel's real
 * counts of pieces and stage-2 L3 tables of all VMs have room and the last VM refused for room is not likely to be
 * refused again. A VM on ordinary memory takes as many pieces as the memory's scatter makes of it, which only the
 * kernel's own allocation shows. So the counts of the last refusal stand for it: a VM of vold's starts again once a
 * VM gave pieces or tables back, the pool has room, or kRefusedWaitMs passed. A kernel without the counters leaves
 * the decision to the start itself.
 */
class Room {
  public:
    /* `extraMiB`: what a VM takes from the pool besides its RAM (its firmware region and bounce buffers). */
    Room(PoolReader read, uint64_t extraMiB) : mRead(std::move(read)), mExtraMiB(extraMiB) {}

    /* Whether a VM of `mib` MiB may start at `nowMs` (CLOCK_BOOTTIME), and why not in `why`. */
    bool For(uint64_t mib, int64_t nowMs, std::string* why);

    /* A VM was refused for room: the counts now are the ones a start must beat. */
    void Refused(int64_t nowMs);

  private:
    PoolReader mRead;
    uint64_t mExtraMiB;
    std::mutex mLock;
    bool mRefused = false;
    uint64_t mPieces = 0, mL3 = 0;
    uint64_t mPiecesMax = std::numeric_limits<uint64_t>::max();
    uint64_t mL3Max = std::numeric_limits<uint64_t>::max();
    int64_t mAtMs = 0;
};

/*
 * A repair with its own VM (a virtual disk's, PublicVolume::onCheckDone): what to do after fsvmd ended it with `rc`.
 * The check that did not finish (kExitRepairLarger) gets the largest VM, a VM refused for room (kExitNoRoom) the
 * same size again once an OBB image's VM stopped for it. Each waits for room, one look a second, `waits` seconds in
 * all, and a refusal costs at least one of them, so the tries end.
 */
struct RepairHooks {
    /* Runs the repair in the largest VM, or in the first VM again, and says what fsvmd ended it with. False when the
     * volume is gone or the repair did not start: nothing more to do. */
    std::function<bool(bool largest, int* rc)> run;
    /* Whether a VM of the repair's size would find room now. */
    std::function<bool(bool largest)> room;
    /* Stops one OBB image's VM for the drive, so that the next try finds room. */
    std::function<void()> stopObb;
    std::function<void()> pause;
};
bool RepairWithRoom(int firstRc, int waits, const RepairHooks& hooks, int* rc);

}  // namespace fsvm
}  // namespace vold
}  // namespace android

#endif
