// SPDX-License-Identifier: MIT
#pragma once

#include <stdint.h>

namespace malum::i2c {

// Polled access to single registers of a slow device. One caller at a time.
template <typename Regs, void (*Delay)(uint32_t)> class Master {
  public:
    Regs regs{};

    // Never faster than asked. Outside 10..400 kHz the nearest limit is used: the device allows no more,
    // and below that a transfer would not fit into kDataUs.
    void set_speed(uint32_t khz) noexcept {
        khz = khz < kMinKhz ? kMinKhz : khz > kMaxKhz ? kMaxKhz : khz;
        const uint32_t phase = (kInputKhz / 16 + khz - 1) / khz;
        regs.wr32(kDivider, (phase - 1) << 16 | (phase - 1));
    }

    bool write(uint8_t device, uint8_t reg, uint8_t value) noexcept {
        if (device > kLastAddress) return false;
        bool ok = start(kOn | kNakEnds);
        if (ok) {
            regs.wr32(kSendData, uint32_t{value} << 16 | uint32_t{reg} << 8 | uint32_t{device} << 1);
            regs.wr32(kSendCount, 3);
            ok = wait(kSent | kNak, kDataUs) & kSent;
        }
        return stop() && ok;
    }

    // value is changed only on success.
    bool read(uint8_t device, uint8_t reg, uint8_t &value) noexcept {
        if (device > kLastAddress) return false;
        // The only byte is also the last one: acknowledging it would let the device hold the bus.
        bool ok = start(kOn | kNakEnds | kAddressThenReceive | kRefuseLast);
        uint32_t data = 0;
        if (ok) {
            regs.wr32(kDeviceAddress, kValid | uint32_t{device} << 1 | 1);
            regs.wr32(kRegisterAddress, kValid | reg);
            regs.wr32(kReceiveCount, 1);
            ok = wait(kReceived | kNak, kDataUs) & kReceived;
            data = regs.rd32(kReceiveData);
        }
        if (!stop() || !ok) return false;
        value = static_cast<uint8_t>(data);
        return true;
    }

  private:
    static constexpr uint32_t kInputKhz = 200000, kMinKhz = 10, kMaxKhz = 400;
    static constexpr uint8_t kLastAddress = 0x7F;

    // Together 7 ms. The longest transfer, a read at 10 kHz, moves about 40 bits in 4 ms.
    static constexpr uint32_t kBusUs = 1000, kDataUs = 5000, kPollUs = 10;

    static constexpr uint32_t kControl = 0x00, kDivider = 0x04, kDeviceAddress = 0x08,
                              kRegisterAddress = 0x0C, kSendCount = 0x10, kReceiveCount = 0x14,
                              kInterrupts = 0x18, kEvents = 0x1C, kSendData = 0x100, kReceiveData = 0x200;
    static constexpr uint32_t kOn = 1u << 0, kAddressThenReceive = 1u << 1, kStart = 1u << 3, kStop = 1u << 4,
                              kRefuseLast = 1u << 5, kNakEnds = 1u << 6;
    static constexpr uint32_t kSent = 1u << 2, kReceived = 1u << 3, kStarted = 1u << 4, kStopped = 1u << 5,
                              kNak = 1u << 6, kAllEvents = 0x7F;
    static constexpr uint32_t kValid = 1u << 24;

    // Returns the last events seen, also when none of the wanted ones came in time.
    uint32_t wait(uint32_t wanted, uint32_t limit_us) const noexcept {
        for (uint32_t waited = 0;; waited += kPollUs) {
            const uint32_t events = regs.rd32(kEvents);
            if ((events & wanted) || waited >= limit_us) return events;
            Delay(kPollUs);
        }
    }

    bool start(uint32_t control) const noexcept {
        // Off first, so that nothing still running can record an event after the clearing. Each event happens
        // once per transfer, so this one clearing is enough.
        regs.wr32(kControl, 0);
        regs.wr32(kInterrupts, 0);
        regs.wr32(kEvents, kAllEvents);
        regs.wr32(kControl, control | kStart);
        const bool started = wait(kStarted, kBusUs) & kStarted;
        // The request stays set by itself and would cause another start.
        regs.wr32(kControl, control);
        return started;
    }

    // Needed after a failure too, even a failed start: the bus may be occupied by then.
    bool stop() const noexcept {
        regs.wr32(kControl, kOn | kStop);
        const uint32_t events = wait(kStopped, kBusUs);
        regs.wr32(kControl, 0);
        // The NAK is judged only here, so that one recorded just after the last byte still counts.
        return (events & kStopped) && !(events & kNak);
    }
};

} // namespace malum::i2c
