// SPDX-License-Identifier: MIT
#pragma once
/* The clock chip of the Orange Pi 5, a HYM8563 on I2C 6, for the clock of rtc_boot.hpp. From MordorMinion/ProjectMalum
 * (d07dd2f), where the pins were those of the Orange Pi 5 Plus. Here the board connects them first. The bus also has
 * the USB-C and the audio chip; only the clock chip is addressed. */

#include <stdint.h>

namespace malum::rtc {

struct ChipTime {
    uint32_t epoch; /* 0: none. The chip then still takes store_chip(). */
    uint32_t began; /* as in Hym8563::read() */
    uint64_t at_us; /* the uptime at which this second began */
};
/* Waits for the chip's next second, so up to 1 s. */
ChipTime read_chip() noexcept;
/* Sets the chip, if there is one. Takes 5 ms. */
bool store_chip(uint32_t epoch, uint32_t began) noexcept;
/* Returns when the chip's next second begins, false if none does. */
bool wait_for_chip_second() noexcept;

} // namespace malum::rtc
