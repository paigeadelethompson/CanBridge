# AGENTS.md

Guidance for AI agents working in this repository.

## What this is

Firmware and host tooling for a wireless **CAN bridge** built on Waveshare **ESP32-S3-DEV-KIT-NXRX** boards (ESP32-S3-WROOM-1, 8 MB octal PSRAM, 4 MB flash, Wi-Fi + BLE 5):

- `src/` - ESP-IDF 5.5 firmware: TWAI CAN driver, ESP-NOW transport, bridge core, framed serial protocol.
- `cli/` - Python host CLI (`canbridge`, poetry package) for settings, pcap dumping and frame injection.

Each device sits on one CAN bus; nodes with the same group merge their buses into one logical bus. Radio frames are never re-broadcast, so there are no loops.

**License**: proprietary and confidential, internal tool of Ravenhammer Research Inc. Every source file carries the copyright header; see `LICENSE`. Do not add code that implies redistribution rights.

## Commands

```sh
pio run                                      # build firmware (must pass)
pio run -t upload                            # flash
pio run -t monitor                           # raw serial (binary protocol)
cd cli && poetry install                     # host CLI dependencies (once)
cd cli && poetry run canbridge --help        # host CLI
```

- Upload/monitor and the bridge protocol use the **CH343** port (`/dev/cuaU*` on FreeBSD, `/dev/ttyUSB*` on Linux). The other port is the S3 native USB.
- On FreeBSD serial devices may need group `dialer`/`uucp` access or `sudo`.
- First build downloads framework packages - it is slow; do not interrupt it.

## Host-specific setup (FreeBSD)

This machine is FreeBSD. Espressif ships no FreeBSD Xtensa toolchain, so `platformio.ini` overrides packages with Linux builds that run through the `linux64` compatibility layer:

- `platformio/toolchain-xtensa-esp-elf` -> `/home/can/toolchains/xtensa-esp-elf`
- `espressif/toolchain-riscv32-esp` -> `/home/can/toolchains/riscv32-esp-stub` (unused ULP toolchain)
- `platformio/toolchain-esp32ulp` -> `/home/can/toolchains/esp32ulp-stub`
- `espressif/tool-xtensa-esp-elf-gdb` -> `/home/can/toolchains/gdb-stub`
- `espressif/tool-riscv32-esp-elf-gdb` -> `/home/can/toolchains/riscv-gdb-stub`

`intelhex` and `pyserial` must be importable by `/usr/local/bin/python3.11` (the interpreter behind the `pio` launcher). Do not delete the `platform_packages` block on this machine.

## ESP-IDF configuration

- The generated config is `sdkconfig.esp32s3-devkit` (not source - never commit it).
- Defaults live in `sdkconfig.defaults`. They are only applied when the generated file is absent: after editing `sdkconfig.defaults`, delete `sdkconfig.esp32s3-devkit` and rebuild.

## Protocol

The serial protocol is defined in `src/serial.h` and mirrored in `cli/canbridge/protocol.py`. When changing the wire format, update **both** sides and keep the CAN event layout (direction, uptime, origin MAC, 14-byte CAN frame) in sync.

## Hardware facts that affect code

- **GPIO35/36/37 are reserved** by the octal PSRAM - never use them.
- Native USB is on **GPIO19/20**; the CAN transceiver is wired to **GPIO4 (TX) / GPIO5 (RX)**.
- **CAN**: the chip has the TWAI controller, but the board has **no transceiver** - CAN code only makes sense with external hardware on the bus.
- Flash on this unit is **4 MB** and the app partition is 3 MB (`partitions.csv`). Do not raise the flash size without verifying with `esptool.py flash_id`.
- The factory demo firmware is overwritten once this project is flashed; there is nothing to preserve.

## Conventions

- Keep configuration in `sdkconfig.defaults` (ESP-IDF kconfig), not scattered `#define`s.
- Use `ESP_LOGx` with a per-file `TAG`; log output reaches the host as framed events (`serial.c` installs the vprintf hook).
- The `main` component is `src/`; add files to `src/CMakeLists.txt` when adding sources.
- Format C/C++ sources with `clang-format -i` (rules in `.clang-format`) before committing.
- Never commit `.pio/` or `sdkconfig.esp32s3-devkit` (see `.gitignore`).
