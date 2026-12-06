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
