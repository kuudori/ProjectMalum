# Notes

Read: CONTRACT.md, specs/i2c.md, specs/watchdog.md. Nothing else. The code has only been run against the host models, not on a board.

## I2C: order of steps
1. Controller off, interrupts off, all events cleared. Off comes first so that nothing left running can record an event after the clearing.
2. Start requested and awaited, then the request taken back, because a request still set causes another start.
3. Write: address, register and value as three bytes in mode 0. Read: mode 1 with both addresses marked valid, one byte, answered with NAK
   because it is the last one and an acknowledged device could hold the bus.
4. Stop, also after every failure including a failed start, then controller off.

The waits are bounded to 1 + 5 + 1 ms, polled every 10 us, which leaves room for the overhead of `Delay` and the register accesses.

## I2C: left open, and the choice
- NAK and "all sent" may come together or one after the other: a NAK seen at any time up to the end of the stop makes the call fail.
- A stop that does not complete makes the call fail, even if the byte had arrived.
- Which half of the divider is SCL high: both get the same value, rounded up, so the clock is never faster than asked.
- Speeds outside 10..400 kHz are clamped. Below 10 kHz a transfer would not fit into the time limit.
- Without `set_speed` the divider stays as the boot loader left it.
- Whether switching on and requesting the start may be one write: it is one write, since no wait between them is described.
- Whether the address registers take values while the controller is off: they are written after the start, when it is on.
- Freeing a bus that a device already holds is not described and not attempted; the call fails.

## Watchdog: order of steps
- `open_clocks`: clocks, then resets, so that the blocks leave reset clocked. Only bits 0 and 1 are selected. Then both words are read back.
- `arm`: longest range and a feeding first, because the boot loader's period may be almost over. Then on, with reset at the first expiry and
  the pulse length kept. Then a second feeding. Then the count is read twice, 100 us apart, and must have fallen.

## Watchdog: left open, and the choice
- Whether clocks or resets come first, and whether the blocks need time after reset: no time is given and `open_clocks` has no delay, so
  only the read-back lies between the release and the first access. Worth checking on the board.
- A stopped counter clock alone might not make accesses hang, but `open_clocks` returns false for it too.
- Whether a feeding counts while the watchdog is off: hence the second feeding.
- How fast a feeding takes effect: 100 us pass before the first reading, so that its jump is not taken for counting.
- The period returned comes from the range read back, so a refused range is not reported as the longest one. If bit 0 of the control word does
  not stay set, the result is 0. If bit 1 does not clear, that is not reported; the reset would then come at the second expiry.

## Recalled drivers
- While deciding on the second feeding I recalled that Linux's driver for this watchdog family also feeds right after switching on. I went back
  to the description; the step stands on its open question above, not on that memory.
- I also recalled in outline that Linux's driver for this I2C controller switches on and requests the start in one write. I chose the same here
  for the reason given above.
- No code, names or comments were taken from either. A reviewer who wants more distance can look at these two places.
