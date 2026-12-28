// SPDX-License-Identifier: MIT
#pragma once
#include <stdint.h>

/* The clock chip HYM8563, a PCF8563 by another maker: seconds to years as decimal digits, in UTC as Linux keeps it. Registers:
 * the PCF8563's data sheet. From MordorMinion/ProjectMalum (d07dd2f). */
namespace malum::rtc {

/* Days since 1970 of a date from 2000 to 2099, where every fourth year has a 29 February. */
constexpr uint32_t days_since_1970(uint32_t year, uint32_t month, uint32_t day) noexcept {
    constexpr uint16_t before[] = {0, 31, 59, 90, 120, 151, 181, 212, 243, 273, 304, 334};
    const uint32_t n = year - 2000u;
    return 10957u + n * 365u + (n + 3u) / 4u + before[month - 1u] + (month > 2u && n % 4u == 0u ? 1u : 0u) +
           day - 1u;
}

/* `Bus`: read(device, register, value) and write(device, register, value), false on an error */
template <typename Bus> class Hym8563 {
  public:
    Bus &bus;

    enum class Is { Right, Stopped, Silent };

    /* Stopped: it was without power, or holds no date. `began` is what write() left with the date, or 0. Never after `epoch`. */
    Is read(uint32_t &epoch, uint32_t &began) noexcept {
        for (uint32_t tries = 0; tries < 3u; ++tries) {
            uint8_t v[7], again = 0u, control = 0u;
            if (!bus.read(kDevice, kControl, control)) return Is::Silent;
            if (control & kStop) return Is::Stopped;
            for (uint8_t i = 0; i < 7u; ++i)
                if (!bus.read(kDevice, static_cast<uint8_t>(kSeconds + i), v[i])) return Is::Silent;
            if (!bus.read(kDevice, kSeconds, again)) return Is::Silent;
            if ((v[0] | again) & kLost) return Is::Stopped;
            if ((again & 0x7fu) < v[0]) continue; /* a minute went by in between */
            const uint32_t second = digits(v[0], 0x7fu), minute = digits(v[1], 0x7fu),
                           hour = digits(v[2], 0x3fu), day = digits(v[3], 0x3fu), month = digits(v[5], 0x1fu),
                           year = digits(v[6], 0xffu);
            if (second > 59u || minute > 59u || hour > 23u || day < 1u || day > 31u || month < 1u ||
                month > 12u || year > 99u)
                return Is::Stopped;
            constexpr uint8_t lengths[] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
            if (day > lengths[month - 1] + unsigned(month == 2 && year % 4 == 0)) return Is::Stopped;
            const uint32_t days = days_since_1970(2000u + year, month, day);
            epoch = ((days * 24u + hour) * 60u + minute) * 60u + second;
            began = 0u;
            uint8_t kept[5];
            for (uint8_t i = 0; i < 5u; ++i)
                if (!bus.read(kDevice, kKept[i].reg, kept[i])) return Is::Silent;
            uint32_t value = 1u;
            for (uint8_t i = 0; i < 5u; ++i)
                value = value << kKept[i].bits | (kept[i] & ((1u << kKept[i].bits) - 1u));
            if (value <= epoch && (v[4] & 7u) == weekday(days, value)) began = value;
            return Is::Right;
        }
        return Is::Silent;
    }

    /* Returns true when the chip's next second begins. False if none does, or the chip doesn't answer or lost its time. */
    bool wait_second(uint64_t (*now_us)(), void (*sleep_ms)(unsigned)) noexcept {
        uint8_t before, now;
        const auto look = [this](uint8_t &value) {
            return bus.read(kDevice, kSeconds, value) && !(value & kLost);
        };
        if (!look(before)) return false;
        for (const uint64_t end = now_us() + 1200000u; now_us() < end; sleep_ms(1u)) {
            if (!look(now)) return false;
            if (now != before) return true;
        }
        return false;
    }

    /* `began`: a time from 2004 to 2038 to keep with the date, or 0. It is lost with the date and never changed without it:
     * both are written while the chip is stopped. */
    bool write(uint32_t epoch, uint32_t began) noexcept {
        const uint32_t days = epoch / 86400u, seconds = epoch % 86400u;
        if (days < days_since_1970(2000u, 1u, 1u) || days > days_since_1970(2099u, 12u, 31u)) return false;
        uint32_t year = 2000u, month = 1u;
        while (year < 2099u && days >= days_since_1970(year + 1u, 1u, 1u))
            ++year;
        while (month < 12u && days >= days_since_1970(year, month + 1u, 1u))
            ++month;
        const uint32_t v[7] = {seconds % 60u,        seconds / 60u % 60u,
                               seconds / 3600u,      days - days_since_1970(year, month, 1u) + 1u,
                               weekday(days, began), month,
                               year - 2000u};
        bool ok = bus.write(kDevice, kControl, kStop);
        for (uint8_t i = 0; ok && i < 7u; ++i)
            ok = bus.write(kDevice, static_cast<uint8_t>(kSeconds + i),
                           static_cast<uint8_t>(v[i] / 10u << 4 | v[i] % 10u));
        ok = ok && bus.write(kDevice, kTimerControl, 3u); /* off, or it would count the last register down */
        for (uint32_t i = 5u, rest = began; ok && i-- > 0u; rest >>= kKept[i].bits)
            ok = bus.write(kDevice, kKept[i].reg,
                           static_cast<uint8_t>((rest & ((1u << kKept[i].bits) - 1u)) | kKept[i].off));
        // Leave STOP set on partial updates. A later complete write can repair the calendar.
        if (!ok) return false;
        for (unsigned attempt = 0; attempt < 2; ++attempt) {
            uint8_t control;
            if (bus.write(kDevice, kControl, 0u) && bus.read(kDevice, kControl, control) &&
                !(control & kStop))
                return true;
        }
        return false;
    }

  private:
    static constexpr uint8_t kDevice = 0x51u, kControl = 0x00u, kStop = 1u << 5, kSeconds = 0x02u,
                             kLost = 0x80u, kTimerControl = 0x0eu;

    /* The alarm's minute, hour, day and weekday and the timer's count, which nothing here uses: 30 bits. `off` keeps the
     * alarm off. */
    struct Kept {
        uint8_t reg, bits, off;
    };
    static constexpr Kept kKept[5] = {
        {0x09u, 7u, 0x80u}, {0x0au, 6u, 0x80u}, {0x0bu, 6u, 0x80u}, {0x0cu, 3u, 0x80u}, {0x0fu, 8u, 0u}};

    /* The chip only counts the weekday on, so a wrong one says that `began` belongs to this date. Another system that sets
     * the chip writes the right one. */
    static constexpr uint32_t weekday(uint32_t days, uint32_t began) noexcept {
        const uint32_t wrong_by = began >> 30 == 1u ? 1u + began % 6u : 0u;
        return (days + 4u + wrong_by) % 7u; /* 1 January 1970 was a Thursday */
    }

    /* 100 and more for what is no number */
    static constexpr uint32_t digits(uint8_t value, uint8_t mask) noexcept {
        const uint32_t v = value & mask;
        return (v & 0xfu) > 9u ? 1000u : (v >> 4) * 10u + (v & 0xfu);
    }
};

} // namespace malum::rtc
