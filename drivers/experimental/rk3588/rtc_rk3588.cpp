// SPDX-License-Identifier: MIT
/* See rtc_rk3588.hpp. Without a battery at the board's connector the chip knows the time only while the board has power. */

#include "rtc_rk3588.hpp"
#include "i2c_rk3588.hpp"
#include "rtc_hym8563.hpp"
#include "malum_platform.hpp"
#include "vma2_kpi.hpp"

namespace malum::rtc {

namespace {

constexpr uint64_t kCru = 0xfd7c0000u, kI2c6 = 0xfec80000u;

using Bus = i2c::Master<MmioRegion, kpi_IODelay>;
Bus g_bus{};
Hym8563<Bus> g_chip{g_bus};
IOLock *g_lock = nullptr; /* there once the chip has answered */

/* Clock, gates and resets of I2C6: first looked up in Linux v6.14 (clk-rk3588.c, rst-rk3588.c), then compared with the
 * RK3588 TRM Part 1 V1.0, chapter 2. */
bool connect() noexcept {
    constexpr uint32_t kBus = 1u << 13u;       /* PCLK_I2C6 in gate 10, SRST_P_I2C6 in reset 10 */
    constexpr uint32_t kController = 1u << 5u; /* CLK_I2C6 in gate 11, SRST_I2C6 in reset 11 */
    MmioRegion cru;
    if (!cru.map(kCru, 0x1000u) || !g_bus.regs.map(kI2c6, 0x1000u)) return false;
    cru.wr32(0x398u, 1u << (11u + 16u));                           /* CLKSEL38: 200 MHz */
    for (uint32_t base = 0x800u; base <= 0xA00u; base += 0x200u) { /* gates, then resets */
        cru.wr32(base + 10u * 4u, kBus << 16);
        cru.wr32(base + 11u * 4u, kController << 16);
        if ((cru.rd32(base + 10u * 4u) & kBus) || (cru.rd32(base + 11u * 4u) & kController)) return false;
    }
    g_bus.set_speed(100u);
    return true;
}

} // namespace

ChipTime read_chip() noexcept {
    ChipTime time{};
    if (!connect()) {
        klog("[MALUM-RTC] no way to the clock chip\n");
        return {};
    }
    auto is = g_chip.read(time.epoch, time.began);
    if (is != Hym8563<Bus>::Is::Silent) g_lock = kpi_IOLockAlloc();
    if (is == Hym8563<Bus>::Is::Right) {
        const bool runs = wait_for_chip_second();
        time.at_us = now_usec();
        is = runs ? g_chip.read(time.epoch, time.began) : Hym8563<Bus>::Is::Stopped;
        if (is == Hym8563<Bus>::Is::Right) return time;
    }
    klog(is == Hym8563<Bus>::Is::Silent
             ? "[MALUM-RTC] the clock chip does not answer\n"
             : "[MALUM-RTC] the clock chip was without power and has no time yet\n");
    return {};
}

bool store_chip(uint32_t epoch, uint32_t began) noexcept {
    if (!g_lock) return false;
    const platform::ScopedIoLock lock(g_lock);
    const bool ok = g_chip.write(epoch, began);
    if (!ok) klog("[MALUM-RTC] the clock chip did not take %u\n", epoch);
    return ok;
}

bool wait_for_chip_second() noexcept {
    if (!g_lock) return false;
    const platform::ScopedIoLock lock(g_lock);
    return g_chip.wait_second(now_usec, kpi_IOSleep);
}

} // namespace malum::rtc
