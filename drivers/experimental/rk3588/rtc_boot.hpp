// SPDX-License-Identifier: MIT
#pragma once
/* The IORTC of the Orange Pi 5. It counts by itself from the time that the board's clock chip has at boot. If the chip has
 * none, from the boot-arg `malum_epoch=` (seconds since 1970, not later than now), or else from the date this software was
 * made: wrong, but late enough for certificates, so that macOS can get the time from the network. What macOS then sets
 * goes to the chip.
 *
 * It also serves macOS's monotonic counter, kern.monotonicclock_usecs. `timed` saves the time together with the counter, and
 * after a restart it trusts what it saved, and leaves the clock alone, only if the counter didn't go back and
 * kern.monotoniclock_offset_usecs isn't 0. Otherwise it sets the clock back to when it saved. In a virtual machine the host
 * keeps the counter and NVRAM the offset; here both come from the chip and are lost with its power (rtc_hym8563.hpp).
 *
 * From MordorMinion/ProjectMalum (d07dd2f, d2f6a9c). */

#include "rtc_policy.hpp"
#include <stdint.h>

namespace malum::rtc {

struct StartTime {
    enum class From { Chip, BootArg, Floor } from;
    uint32_t epoch;
};

/* `chip` and `arg` are 0 for none. The boot-arg is older than now, so a chip that is behind it holds a wrong time. */
constexpr StartTime choose_start(uint32_t chip, uint64_t arg) noexcept {
    const bool arg_ok = arg <= 0xFFFFFFFFu && epoch_plausible(static_cast<uint32_t>(arg));
    if (epoch_plausible(chip) && (!arg_ok || chip >= arg)) return {StartTime::From::Chip, chip};
    if (arg_ok) return {StartTime::From::BootArg, static_cast<uint32_t>(arg)};
    return {StartTime::From::Floor, kFloorEpoch};
}

/* The board has connected the chip's pins. */
bool start_clock() noexcept;

} // namespace malum::rtc
