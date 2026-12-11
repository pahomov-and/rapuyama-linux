**English** | [Українська](hw-map.uk.md)

# Nokia E72 hardware map

Target: **RM-530**, Symbian 9.3 / S60 3.2, application ROM 081.003, modem firmware (ISASW) 091.003, which
passes all 88 byte checks of NathansLab's map for 091.004. SoC RapuYama, CPU ARM1176JZF-S (MIDR
`0x410fb764`), 128 MB RAM from `0x10000000`.

Everything here was used by a working Linux on the phone (the driver named in the table) or read from a
RAM dump of the running Symbian (`e72dump`, 128 MB from phys `0x10000000`, not distributable). The
device trees are in [e72-kernel](https://github.com/pahomov-and/e72-kernel) `arch/arm/boot/dts/nokia/`;
the system around them in [e72-linux](https://github.com/pahomov-and/e72-linux). Addresses are physical
unless marked `V:` (Symbian kernel virtual).

## Memory

| Range | What |
|---|---|
| `0x10000000` | Symbian's L1 page table at the handoff (the loader reads it) |
| `0x10140000` + `0x80000` | DSP buffer window (DSP address = phys − `0x10000000`); the PCM ring is in it |
| `0x11600000`–`0x17000000` | Linux RAM (`memory@11600000`) |
| `0x17000000` | RAM console of the loader (`RB_LOGPHYS`) |
| `0x17b60000` + `0x180000` | modem top region, holds DSP pool 2 at `0x17c90000` (`0x50000`) |
| `0x17d50000` + `0x280000` | modem firmware data (V `0xc6800000`) |
| `0x17fe0000` + `0x10000` | modem: secure message pool |
| `0x10480000` | modem firmware code (V `0xc6300000`) |
| `0x30003ce0` | SRAM: MDI rings to the DSP (`nokia,e5-mdi`) |

## SoC blocks

| Base | Block | Linux | State |
|---|---|---|---|
| `0x20400000` (+ `0x20033400`) | interrupt controller, 421 lines | `nokia,rapuyama-intc` | works |
| `0x20500000` | L2 cache (L220) | `arm,l220-cache` | works |
| `0x20040180` + `0x20033350` | system tick (IRQ 35), 32 kHz counter | `nokia,rapuyama-e5-timer` | works |
| `0x20032f00` (+ `0x20020804`) | clock generator (CGC): gates, PLLs | `nokia,rapuyama-cgc` | works; audio: resources `0x22` ACodec (gate `0x28`) and `0x21` DspSpi1 (gate `0x27`, cgc+`0x180` bit 4, the microphone's way to the DSP) |
| `0x20032600`, `0x20033000` | CPU clock: PLL0 word `0x20032604` = `(M << 5) \| N`, f = 38.4 MHz × M / (N + 1); 192 MHz alternate source | `nokia,rapuyama-cpufreq` | 192 / 450 / 597 MHz at run time |
| `0x20025800`, `0x20024800` | display (RFBI + graphics controller, IRQ 146), 320 × 240 | `nokia,rapuyama-e5-rfbi` | works |
| `0x20031900` (+ `0x20033400`) | GPIO, 5 banks; keypad matrix | `nokia,rapuyama-gpio`, `-e5-keypad` | works |
| `0x20032800` | MMC, SD card (IRQ 173) | `nokia,rapuyama-mmc` | works |
| `0x20038800` | USB, MUSB (IRQs 183, 215) | `nokia,rapuyama-musb` | gadget works |
| `0x20040780` | DMA (IRQs 1–5) | `nokia,rapuyama-gdma` | works |
| `0x20020600` | SPI 2 → WLAN TI WL1251 | `nokia,rapuyama-e5-spi`, `ti,wl1251` | works |
| `0x20030700` (+ `0x200336c4` …) | CBUS to the PMIC (Gazoo), SoC watchdog | `nokia,rapuyama-wdt` | works |
| `0x20032200` | I2C 0 (IRQ 150) | `nokia,rapuyama-i2c` | works |
| `0x20032500` | I2C 3, high speed (Linux `/dev/i2c-1`) | `nokia,rapuyama-hs-i2c` | works |
| `0x20038300` | SIM interface (IRQs 177–182) | `nokia,e5-sim-bridge` | works (modem runtime); the 32-byte receive FIFO is drained by the bridge while the card talks |
| `0x20040280` | doorbells to the DSP (MDI) | `nokia,e5-mdi` | works |

## I2C devices

| Bus, address | Chip | Linux | Notes |
|---|---|---|---|
| I2C 0, `0x33` | Avago ADBS-A320 optical trackpad | userspace (e72shell, `/dev/i2c-0`) | RESET GPIO 14, SHUTDOWN 13, MOTION 15 (IRQ 331) |
| I2C 0, `0x1d` | ST LIS302DL accelerometer (`WHO_AM_I` `0x3b`) | `st,lis302dl` (IIO) | INT1 GPIO 12 (IRQ 328), INT2 GPIO 44 (IRQ 360); not bound by Symbian |
| I2C 0, `0x0f` | AKM AK8974 magnetometer (`WIA` `0x48`) | `asahi-kasei,ak8974` (IIO) | DRDY GPIO 40 (IRQ 356), INT GPIO 41 (IRQ 357); not bound by Symbian |
| I2C 3, `0x29` | TAOS TSL2563 ambient light | `amstaos,tsl2563` | |
| I2C 3, `0x6b` | TI bq24151 charger | `ti,bq24151` | Symbian leaves it in high impedance: clear it before charging |
| I2C 3, `0x33` | TI LP5523 LED driver: keyboard light (channels 0–3), navi light (channels 6–7 = D7, D8, PWM 0x1c–0x1d, 10 mA; checked on the phone) | userspace (`e72-lights`) | left running by Symbian |
| I2C 3, `0x18` | TI TLV320AIC3254 voice codec | the modem firmware, the runtime does the transfers | see Audio outputs |
| I2C 3, `0x60` | TI TPA6130A2 headphone amplifier | not driven yet (the firmware's requests are refused) | see Audio outputs |

The modem firmware's own I2C requests are refused by the runtime (the charger bus belongs to Linux), except
the voice codec's: the runtime does those transfers itself on `/dev/i2c-1` (`linux/e5-cell/sim/e5rt-sim.c`).

## Keypad

Rows (GPIO) 26 119 35 24 120 121 38 36, columns 61 60 59 58 62 57 56. Row interrupts go through the GPIO
enable register: one level-low line per row, at the GPIO interrupt block's logical numbers (119/120/121 →
101/102/103), the same lines Symbian binds (see Interrupts).

## Interrupts

Symbian's table of handlers is at `V:0xc8001f50`, as on the E5: 421 entries {argument, handler}, default
handler `0x800b1c08`.

- **GPIO → IRQ** as in the E5 map: the egpio handler `0x800a6fdc` gets the GPIO number. Bound on the E72:
  GPIO 15 → 331, 20–22 → 336–338, 24–26 → 340–342, 35/36/38 → 351/352/354, 66 → 382 (316 + n),
  119–122 → 303–306 (184 + n). Of these, 24 26 35 36 38 119 120 121 are keypad rows and 15 is the
  trackpad's MOTION; 20, 21, 22, 25, 66 and 122 are left.
- **Sensor lines** (found on the phone 2026-12-11, not bound by Symbian, which polls both sensors): each
  output's polarity flipped over I2C while the raw state of the GPIO interrupt block was read
  (`0x20033408 + 0x40 × bank`). LIS302DL INT1 = GPIO 12, INT2 = GPIO 44 (`CTRL_REG3` IHL and the
  data-ready routing move exactly these bits); AK8974 DRDY = GPIO 40, INT = GPIO 41 (`CTRL2` DRDY polarity,
  `INT_CTRL` polarity). Rising edges through the GPIO interrupt chip: INT1 and INT2 10 of 10 polarity
  flips, DRDY 20 of 20 forced measurements. The LIS302DL's data-ready stays high under single-byte
  reads spread over more than a sample period; a burst read of the outputs clears it.
- Other Symbian bindings: 30 ISA kernel interface, 35 system tick, 99–101 Bluetooth UART, 128–130 SPI 3,
  146 display, 150 I2C 0, 173 MMC, 184–186 SPI 1, 191–193 SPI 2 (WLAN), 202 multimedia,
  276/277 power, 417–420 DMA.
- The modem firmware binds 21 lines itself: 19/21/23 MDI rx/tx/event and 177–182 SIM (served by the
  modem runtime under Linux), and 26, 32, 33, 36, 102, 105, 125–127, 153, 211, 246, 275, 288, 289
  (firmware timers, SPI/DMA-side counters at `0x2003042c`/`0x20030520`, GPIO banks; not served under
  Linux, and registration, GPRS, calls and sound work without them).

## PMIC ADC (Gazoo)

| Channel | Value at rest | What |
|---|---|---|
| 2 | ~291 | battery NTC (the modem firmware reads only this one) |
| 7 | ~232 | probably another NTC (board or PA): falls with load, not proven |
| 8 | 430–457 | battery voltage |
| 9 | ~258 | charger voltage (USB) |

There is no CPU temperature sensor; Symbian's `thermalsensor.dll` reads the battery NTC.

## Modem and sound

- The modem firmware runs under Linux in a userspace runtime (`linux/e5-cell`, e72rt). It talks to the DSP
  through the MDI rings and doorbells, to Linux through ISI/Phonet. It reaches Symbian only through 21 host
  wrappers; 5 of them are cache maintenance (only InvalidateDCache is used).
- Before the handoff the loader turns the radio off (MTC_STATE_REQ RF_INACTIVE): the DSP is idle then.
- DSP buffer window: the runtime gives the firmware a private copy. When the firmware switches the audio
  path on, it writes 0x71a bytes of parameters at DSP address `0x140280` and cleans them
  (CleanInvalidate). The runtime must write those bytes to the real window before reading the range back:
  if they are lost, the DSP faults (report `e4 00 12`) the first time a downlink TBF is added to an uplink
  one.
- Sound: the DSP plays a PCM ring that it allocated when Symbian sent `0x30` once at boot (a second one
  faults the DSP). The table of its buffers is in `aamdaifdriver.ldd`'s `DMdaifDevice` (vtable
  `0x802dff50`, `+52` = 1, `+56` → {size, DSP address, 0} × 4); buffer 0 = `0x176c54` + `0xf000` on the
  phones seen so far. The ACodec clock (CGC resource `0x22`) must be on; for the microphone in calls also
  DspSpi1 (`0x21`), which Symbian switches on only late in its boot.

## Audio outputs

| Output | Path | Linux | State |
|---|---|---|---|
| Loudspeaker | DSP → Gazoo H-bridge | audio server control `0c` = 4 | works |
| Headphones | DSP → Gazoo XEARL/R → TPA6130A2 (I2C 3, `0x60`) | SD = GPIO 37; reg1 `0xc0` channels on, reg2 volume 0–63 | amplifier answers; output channel not yet verified |
| Earpiece | DSP EANC port → TLV320AIC3254 (I2C 3, `0x18`) HPL/HPR, differential | reset = GPIO 104; the codec clock (cgc+`0x180` bits 6–7) set for the firmware by the runtime | works in calls |
| Microphones | digital microphones → AIC3254 ADC → DSP (EANC) | supply: PMIC 1.10 bit 4; clocks: DspSpi1 | works in calls |

- On I2C 3 (high speed, `0x20032500`) a combined register read (write + repeated start) of the TPA6130A2
  returns 0; a plain read works.
- The modem firmware turns the codec clock on with `0xc0` at `0x20033084` (set register of `0x20033080`) and
  sets the pin functions of `0x200318a0` (fields 6, 7 to 2); its AIC3254 register sequences: PLL from MCLK
  38.4 MHz, DSP-mode 16-bit interface, left DAC → HPL, HPL → HPR.

## WLAN files

TI WL1251, firmware "Rev 4.0.4.12.12" (200460 bytes, CRC32 `0x38a5a30d`, the same as the E5's), nvs 729
bytes. In the ROM they are in `wlanhwinit.dll` (demand-paged on the E72, another build than the E5's), the
phone's MAC comes from the modem. None of them may be redistributed.

## Unresolved

- The DSP fault 0x23, seen twice in idle (no data, no sound), both at 597 MHz.
- Headphones; Bluetooth (BC02 on UART at `0x20025a00`, IRQs 99–101); camera
  (`0x20034000`, IRQ 201); FM radio.
