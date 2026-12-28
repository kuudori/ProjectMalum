// SPDX-License-Identifier: MIT
/* The clock chip's driver on a chip made of memory: every day from 2000 to 2099, and the chip's faults. Then through a model
 * of the I2C controller, and which time the clock starts with. */
#include "../drivers/experimental/rk3588/i2c_rk3588.hpp"
#include "../drivers/experimental/rk3588/rtc_boot.hpp"
#include "../drivers/experimental/rk3588/rtc_hym8563.hpp"
#include <cstdio>
#include <ctime>

struct Bus {
    uint8_t reg[16] = {0, 0, 0x80};
    int fail_reg = -1, lose_at = -1;
    int reads = 0, fail_at = -1, minute_at = -1;
    bool read(uint8_t device, uint8_t r, uint8_t &v) noexcept {
        if (device != 0x51 || reads++ == fail_at) return false;
        if (reads == minute_at) reg[2] = 0, reg[3]++; /* the chip goes on while it is read */
        v = reg[r];
        if (reads == lose_at) v |= 0x80;
        return true;
    }
    bool write(uint8_t device, uint8_t r, uint8_t v) noexcept {
        if (r == fail_reg) return false;
        reg[r] = v;
        return device == 0x51;
    }
};
using Chip = malum::rtc::Hym8563<Bus>;
#define CHECK(x)                                                                                             \
    if (!(x)) return printf("line %d: %s\n", __LINE__, #x), 1

/* The controller's registers with the chip at 0x51 behind them (i2c-rk3x.c). Any other address gets no answer. */
struct Controller {
    static inline uint8_t chip[16];
    static inline uint32_t reg[0x204 / 4];
    static inline bool other_device, unplugged;

    uint32_t rd32(uint32_t off) const noexcept { return reg[off / 4]; }
    void wr32(uint32_t off, uint32_t v) const noexcept {
        if (off == 0x1c) {
            reg[off / 4] &= ~v;
            return;
        } /* pending: write 1 to clear */
        reg[off / 4] = v;
        uint32_t &pending = reg[0x1c / 4];
        if (off == 0x00 && v & 1u << 3) pending |= 1u << 4;
        if (off == 0x00 && v & 1u << 4) pending |= 1u << 5;
        if (off == 0x10 && v == 3) {
            const uint32_t data = reg[0x100 / 4];
            if (!answers(data & 0xff)) {
                pending |= 1u << 6;
                return;
            }
            chip[data >> 8 & 15] = static_cast<uint8_t>(data >> 16);
            pending |= 1u << 2;
        }
        if (off == 0x14 && v == 1) {
            if (!answers((reg[0x08 / 4] & 0xff) ^ 1u)) {
                pending |= 1u << 6;
                return;
            }
            reg[0x200 / 4] = chip[reg[0x0c / 4] & 15];
            pending |= 1u << 3;
        }
    }
    static bool answers(uint32_t address) noexcept {
        if (address != 0x51u << 1) other_device = true;
        return !unplugged && address == 0x51u << 1;
    }
};
static void no_delay(uint32_t) {}

int main() {
    Bus bus;
    Chip chip{bus};
    uint32_t t = 0, began = 0;
    CHECK(chip.read(t, began) == Chip::Is::Stopped); /* as it is after a power cut */
    for (uint32_t day = 10957; day <= 47481; day++) {
        const uint32_t epoch = day * 86400u + day * 7919u % 86400u;
        const time_t as = epoch;
        struct tm tm;
        gmtime_r(&as, &tm);
        CHECK(chip.write(epoch, 0) && bus.reg[0] == 0);
        CHECK(chip.read(t, began) == Chip::Is::Right && t == epoch);
        CHECK(bus.reg[8] == (tm.tm_year - 100) / 10 * 16 + tm.tm_year % 10 && bus.reg[6] == tm.tm_wday);
        CHECK(bus.reg[7] == (tm.tm_mon + 1) / 10 * 16 + (tm.tm_mon + 1) % 10);
    }
    CHECK(!chip.write(946684799u, 0) && !chip.write(4102444800u, 0)); /* 1999, 2100 */

    CHECK(chip.write(1798300859u, 0)); /* second 59 */
    bus.reads = 0, bus.minute_at = 3;  /* the next minute begins after the seconds were read */
    CHECK(chip.read(t, began) == Chip::Is::Right && t == 1798300860u);
    bus.reg[0] = 0x20;
    CHECK(chip.read(t, began) == Chip::Is::Stopped);
    bus.reg[0] = 0;
    bus.reg[7] = 2;
    bus.reg[5] = 0x31;
    CHECK(chip.read(t, began) == Chip::Is::Stopped);
    bus.fail_reg = 4;
    CHECK(!chip.write(1798300860u, 0) && chip.read(t, began) == Chip::Is::Stopped);
    bus.fail_reg = -1;
    CHECK(chip.write(1798300860u, 0));
    bus.lose_at = bus.reads + 9;
    CHECK(chip.read(t, began) == Chip::Is::Stopped);
    bus.reg[7] = 0x13;
    CHECK(chip.read(t, began) == Chip::Is::Stopped);
    bus.reg[7] = 0x0b;
    CHECK(chip.read(t, began) == Chip::Is::Stopped);
    bus.reads = 0, bus.fail_at = 3;
    CHECK(chip.read(t, began) == Chip::Is::Silent);

    /* A read that fails, or a chip that lost its time, is not the next second. */
    static uint64_t clock_us;
    static Bus *running;
    const auto now_us = [] { return clock_us; };
    const auto stand = [](unsigned ms) { clock_us += ms * 1000; };
    const auto tick = [](unsigned ms) {
        clock_us += ms * 1000;
        if (clock_us % 1000000 == 0) running->reg[2]++;
    };
    bus = Bus{}, running = &bus;
    bus.reg[2] = 0x25;
    CHECK(chip.wait_second(now_us, tick) && clock_us == 1000000);
    CHECK(!chip.wait_second(now_us, stand) && clock_us == 2200000);
    bus.reads = 0, bus.fail_at = 1;
    CHECK(!chip.wait_second(now_us, stand));
    bus.reads = 0, bus.fail_at = -1, bus.lose_at = 2;
    CHECK(!chip.wait_second(now_us, stand));

    using Master = malum::i2c::Master<Controller, no_delay>;
    using I2cChip = malum::rtc::Hym8563<Master>;
    Master master{};
    master.set_speed(100u);
    CHECK(Controller::reg[1] == (124u << 16 | 124u)); /* 200 MHz / 8 / (125 + 125) */
    I2cChip real{master};
    Controller::chip[2] = 0x80;
    CHECK(real.read(t, began) == I2cChip::Is::Stopped);
    CHECK(real.write(1798300860u, 0) && real.read(t, began) == I2cChip::Is::Right && t == 1798300860u);
    CHECK(!Controller::other_device);
    Controller::unplugged = true;
    CHECK(real.read(t, began) == I2cChip::Is::Silent && !real.write(1798300860u, 0));

    using malum::rtc::choose_start;
    using From = malum::rtc::StartTime::From;
    constexpr uint32_t good = 1798300860u, floor = malum::rtc::kFloorEpoch;
    const auto is = [](malum::rtc::StartTime s, From from, uint32_t epoch) {
        return s.from == from && s.epoch == epoch;
    };
    CHECK(is(choose_start(good, 0), From::Chip, good) && is(choose_start(good, good - 5), From::Chip, good));
    CHECK(is(choose_start(good, good + 5), From::BootArg, good + 5)); /* the chip is behind */
    CHECK(is(choose_start(0, good), From::BootArg, good) && is(choose_start(0, 0), From::Floor, floor));
    CHECK(is(choose_start(946684800u, 0), From::Floor, floor) &&
          is(choose_start(4102444799u, 0), From::Floor, floor));
    CHECK(is(choose_start(good, 1ull << 40), From::Chip, good)); /* a boot-arg that is no date */

    /* macOS's counter over restarts. The network says 40 days after the date that the first start made up. */
    bus = Bus{};
    malum::rtc::Counter counter;
    CHECK(chip.read(t, began) == Chip::Is::Stopped && began == 0);
    counter.start(0, 0, 6000000);
    CHECK(counter.at(6000000) == 0);
    uint32_t now = floor + 40 * 86400;
    CHECK(chip.write(now, now - static_cast<uint32_t>(counter.at(66000000) / 1000000)));
    CHECK(chip.read(t, began) == Chip::Is::Right && t == now && began == now - 60);
    CHECK((bus.reg[9] & bus.reg[10] & bus.reg[11] & bus.reg[12] & 0x80) &&
          !(bus.reg[14] & 0x80));     /* alarm, timer off */
    counter.start(t, began, 5000000); /* a restart */
    CHECK(counter.at(5000000) == 60000000);
    now -= 7200; /* a correction backwards, 10 s later, and a restart */
    CHECK(chip.write(now, now - static_cast<uint32_t>(counter.at(15000000) / 1000000)) &&
          chip.read(t, began) == Chip::Is::Right && t == now);
    counter.start(t, began, 5000000);
    CHECK(counter.at(5000000) == 70000000);
    bus.reg[6] = static_cast<uint8_t>((t / 86400 + 4) % 7); /* another system sets the chip */
    CHECK(chip.read(t, began) == Chip::Is::Right && t == now && began == 0);
    CHECK(chip.write(now, now - 70));
    CHECK(chip.write(now, now + 86400) && chip.read(t, began) == Chip::Is::Right &&
          began == 0);  /* a start still to come */
    bus.reg[2] |= 0x80; /* without power */
    CHECK(chip.read(t, began) == Chip::Is::Stopped);
    bus.reg[2] = 0, bus.fail_reg = 0x0b; /* neither the date nor `began` alone */
    CHECK(!chip.write(now, now - 70) && chip.read(t, began) == Chip::Is::Stopped);
    puts("ok");
    return 0;
}
