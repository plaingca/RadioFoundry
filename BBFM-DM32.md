<!-- SPDX-License-Identifier: MIT -->
<!-- Copyright (c) 2026 The RadioFoundry Authors -->
<!-- Copyright (c) 2026 AETV contributors -->

# BBFM for the DM-32UV

This experimental branch adds a signed 8 kHz discriminator RX stream and flat TX RAM
stream on the programming cable. Choose a 25 kHz analog FM simplex channel on the
radio. The station app supports PC audio and optionally uses an RTL-SDR to receive.
The DM32 transmitter was verified on air. The discriminator RX route requires
a measured over-the-air sweep and a two-radio link test.

## Install with the DMR voice codec

Use the [RadioFoundry installer procedure](docs/user/02-installing.md). The published
application image deliberately excludes DVSI AMBE. The installed codec stays in its
dedicated flash region when the running RadioFoundry build is updated through the RAM stub.

On a radio already running RadioFoundry, power it on normally and use the fork's
release image and adjacent JSON manifest together. Run the codec probe, then review the dry run, flash, and repeat the probe.
Replace PORT with the programming cable's COM or tty device.

```text
rfoundry probe --port PORT
rfoundry flash rfoundry-dm32-v26.12b1.bin --board dm32 --port PORT --route stub --codec keep --dry-run
rfoundry flash rfoundry-dm32-v26.12b1.bin --board dm32 --port PORT --route stub --codec keep
rfoundry probe --port PORT
```

Proceed with the keep command when the probe reports a valid codec such as
`dm32-048`. The dry run should identify the preserved codec region. If the codec
is missing, or this is the first RadioFoundry install, supply a supported
manufacturer image using the normal RadioFoundry flow. The vendor updater erases
the application's codec region and requires the merged codec image. The recognized
stock firmware versions and initial migration steps are in the
[DM32 migration guide](docs/user/19-moving-from-stock-dm32.md).

```text
rfoundry flash rfoundry-dm32-v26.12b1.bin --board dm32 --port PORT --route bootloader --codec merge --stock STOCK.bin
```

The bootloader command requires a recognized stock file supplied by the operator.

## Build

```sh
git submodule update --init
make BOARD=dm32 CONFIG_FM_SAMPLE_STREAM=y
```

The source retains RadioFoundry's MIT notices and third-party attribution.

## Upstream RX filter bench

The existing cable profile reads the HR_C7000's FM RX RAM. Selecting the
discriminator clears its baseband voice filter. The baseband still receives
the analog audio output of the RF chip through the board's audio switch.
The RF chip on the measured classic board reads back as a BK4819
(`0x4819`), and its audio filter register `0x2b` read `0xc000` during an
ordinary cable RX session. That value leaves the upstream HPF, LPF, and
de-emphasis enabled. [Beken BK4819 V3 register list](https://alfaexploit.com/files/BK4819V3Registers_List_20201218.pdf)

An opt-in prototype uses those documented filter bits while keeping the
normal FM audio output selected. It requires the classic setup and the
matching chip ID. It verifies both the RF and baseband readbacks at entry
and restores the owned filter bits on exit. This profile is off in a
default build.

```sh
make BOARD=dm32 CONFIG_FM_SAMPLE_STREAM=y CONFIG_FM_RX_FILTER_BYPASS=y
```

On a bench authorized to run the prototype, select the same wide analog FM
channel for both captures. Start the capture before the calibration fixture
and use the same RF level, receive gain, and fixture in both arms. Record
an independent SDR reference. The capture tool only requests receive
operations.

```sh
python3 tools/capture_fm_rx.py --port "$PORT" --gain 1 --seconds 25 ordinary.s8
python3 tools/capture_fm_rx.py --port "$PORT" --gain 1 --seconds 25 --upstream-bypass bypass.s8
```

The second capture's JSON should show RF readbacks `0xc000`, `0xc700`, and
`0xc000` on the measured board, with the baseband voice filter clear during
the session and a confirmed restoration flag after it. In both arms compare
the tone response relative to 750 Hz, levels and clipping, cable gaps, and
KVAE frame recovery over the same complete speech window. Use the optional
station MMSE for ordinary cable RX and leave it off when evaluating the
upstream bypass. Use a separate playback control through the SDR. A
temporary register A/B on the existing firmware improved aligned STOI on the
first gap-free 2.0 seconds from 0.724 with station MMSE to 0.960 with upstream
bypass. Cable gaps prevented a full-utterance comparison in that trial.
