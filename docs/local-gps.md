# Local GPS integration plan (4-inch NMEA display, V4)

**Status: hardware untested.** Confirm the installed NMEA build includes connected
GPS support; bench verification is still required. This hobby
system is not certified for navigation or anchor safety; retain independent
primary instruments and anchor watch.

The proposed receive-only path is u-blox ANN-MB5 antenna → SparkFun GPS-24114
NEO-F10N → Waveshare TTL TO RS485 (C), or (B) as an alternative → V4 display
H4 RS485. It is separate from the existing CAN connection and from the
[network NMEA0183 inputs](nmea0183.md). It is not a direct TTL connection to
the display.

## Wiring and power

Disconnect power before wiring. Confirm the board is **V4**, connector orientation,
pin numbering and labels against the [V4 schematic](https://github.com/waveshareteam/ESP32-S3-Touch-LCD-4/blob/main/hardware/schematics/ESP32-S3-Touch-LCD-4%20V4.0.pdf)
and the physical boards; do not assume the same pinout on V3.

| From | To | Purpose |
|---|---|---|
| Display H4-7 `I2C_VCC` | GPS J2-8 `3V3` and converter TTL-side VCC | 3.3 V supply, **only after verification below** |
| Display H4-8 GND | GPS J2-9 GND and converter TTL-side GND | Common TTL signal/power ground |
| GPS J2-6 TX | Converter TTL input TXD | GPS serial output |
| Converter A+ | Display H4-3 A | RS485 differential pair |
| Converter B− | Display H4-4 B | RS485 differential pair |
| Converter signal ground, if provided | Display H4-8 GND | Common signal reference |
| ANN-MB5 SMA plug | GPS SMA jack | Antenna and bias supply |

Verify the H3 3.3 V selection and measure H4-7 relative to H4-8 before
connecting the GPS or converter. Never assume that `I2C_VCC` is 3.3 V. Verify
the connector contacts and converter TXD input against the manufacturer
documentation and markings. Use a short twisted pair for A/B. The converter's
TTL ground, GPS ground and display ground must be common. Connecting an
isolated converter's signal ground to this common ground may defeat its
isolation; check the actual converter terminals and installation's
common-mode and isolation requirements before wiring.

Leave GPS RX, 5V, PPS, EVENT, SAFE and RESET, and the converter TTL output RXD,
unconnected. The NEO-F10N has one UART and **no I2C interface**; the H4 power
pin name does not imply an I2C connection. Never connect GPS TTL TX directly
to H4 A/B. Initially leave both the display and converter RS485 terminators
off; check the particular converter's switch or solder jumper and actual
default. Assess termination and bias for the actual cable and measured
waveforms rather than assuming either is needed.

Preserve the existing CAN H/L wiring and CAN termination. The display CAN
interface is non-isolated: the common power/ground path and external equipment
can create ground loops, backfeeding or damaging voltage differences. Assess
the whole power system and isolation before connecting it to a boat network.
Do not treat the converter's isolation as isolation of CAN or of the GPS power.

## Firmware setup

In Network Setup, enable **Enable connected GPS**, choose **Local only** or
**Primary with local fallback**, and select **Save & Reboot**. The setting is
off by default and does not change the existing primary input. With fallback,
the display uses a fresh primary position and waits 120 seconds after its last
valid position before selecting a fresh local fix. A fix older than five
seconds is not fresh. If no primary fix has arrived since startup, a fresh
local fix can be used immediately; returning to primary requires three
qualifying fixes. Network Setup reports the selected source and receiver status.
The Anchor Watch advisory does not replace the primary GPS or drag alarm.

## Provisioning

1. With the display supply disconnected, connect the GPS by USB-C to a
   computer. Confirm the UART emits checksummed NMEA RMC and GGA at 38400 baud,
   8 data bits, no parity, one stop bit, and 1 Hz. Check the settings persist
   through a power cycle; verify actual sentences rather than relying on
   defaults. A cold receiver may output sentences without a valid fix.
2. Do **not** apply Moorpheus's UBX-only configuration: this integration
   requires NMEA output. The NEO-F10N's UART settings and message output are
   configurable; restore NMEA if previously changed.
3. After provisioning, disconnect USB and cut both SparkFun `USB-TX` and
   `USB-RX` jumpers as its hardware guide directs to prevent UART contention.
   Reconnecting for later USB configuration requires restoring those jumpers
   or using an appropriate separate UART adapter. Do not have the GPS USB
   plugged in while the display supplies the GPS; avoid conflicting power
   paths and backfeeding.

## Bench acceptance checklist

These are **targets to test**, not results. Record firmware version, wiring,
supply, test conditions and observed timings. Verify the fallback policy's
exact threshold semantics before sign-off.

- [ ] Measure the supply voltage and startup ramp at the GPS and converter,
      including brownouts and transients. Measure total current under startup
      and normal operation with WiFi and backlight active; verify the display
      regulator, wiring and supply have adequate margin.
- [ ] Measure antenna bias at the SMA **under antenna load** using a suitable
      bias tee or test fixture without shorting the RF connector. It must be
      at least 3.0 V, the ANN-MB5 minimum. A nominal 3.3 V rail alone does not
      prove this: receiver and bias-path voltage drops matter. If it fails,
      stop and resolve the power design before use.
- [ ] Under open sky, run for at least one hour with clean reception, valid
      checksummed 1 Hz RMC/GGA and stable supply; record errors and dropouts.
- [ ] Exercise primary-source loss and recovery at the approved 5 s and 120 s
      fallback thresholds and the three-fix return condition. Record actual
      source transitions and verify no premature return.
- [ ] With local GPS disabled, verify no local UART is opened or read.
- [ ] With local GPS enabled but disconnected, verify a warning at 10 s and
      that primary-source anchor operations continue working.
- [ ] From cold acquisition without a fix, verify the waiting state, not a
      false valid position; verify recovery once valid fixes arrive.

Cold acquisition, antenna placement, RF interference, voltage margin and the
display power budget remain unverified. A passing bench test does not make the
system suitable as the sole navigation or anchor safety device.

## Sources

- [SparkFun NEO-F10N hardware overview](https://docs.sparkfun.com/SparkFun_u-blox_NEO-F10N/hardware_overview/) — UART, power and USB jumpers.
- Waveshare [V4 schematic](https://github.com/waveshareteam/ESP32-S3-Touch-LCD-4/blob/main/hardware/schematics/ESP32-S3-Touch-LCD-4%20V4.0.pdf) and [display wiki](https://www.waveshare.com/wiki/ESP32-S3-Touch-LCD-4).
- Waveshare [TTL TO RS485 (C) wiki](https://www.waveshare.com/wiki/TTL_TO_RS485_(C)) and [(B) wiki](https://www.waveshare.com/wiki/TTL_TO_RS485_(B)).
- u-blox [ANN-MB5 datasheet](https://content.u-blox.com/sites/default/files/documents/ANN-MB5_Datasheet_UBX-22038811.pdf) — antenna supply range.
- Moorpheus references: [NEO-F10N](https://github.com/frye/moorpheus/blob/main/docs/data/sparkfun-neo-f10n-gnss.md),
  [display](https://github.com/frye/moorpheus/blob/main/docs/data/waveshare-esp32-s3-touch-lcd-4.md),
  and [TTL-to-RS485 (C)](https://github.com/frye/moorpheus/blob/main/docs/data/waveshare-ttl-to-rs485-c.md).
