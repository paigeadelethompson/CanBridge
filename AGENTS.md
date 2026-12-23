# AGENTS.md

Guidance for AI agents working in this repository.

## What this is

Firmware and host tooling for a wireless **CAN bridge** / wired **CAN gateway**:

- **ESP32-S3** (Waveshare ESP32-S3-DEV-KIT-NXRX, one TWAI controller): one device per CAN bus; buses in the same group merge into one logical bus.
- **ESP32-C6 / ESP32-C5** (generic board, two TWAI controllers): one device on two CAN buses, gateway between them plus a per-bus ESP-NOW group. Group isolation is absolute - radio frames never cross groups via the gateway.

- `src/` - ESP-IDF 5.5 firmware: TWAI backends (legacy `_v2` handle API on S3/C6, node API classic mode on C5, all inside `can.c`), ESP-NOW transport (link protocol v2), bridge core (`bridge.c` + pure `route.c`), framed serial protocol.
- `cli/` - Python host CLI (`canbridge`, poetry package) for settings, pcap dumping and frame injection.
- Classic CAN only everywhere; C5 FD frames are dropped/counted. Radio frames are never re-broadcast.

**License**: proprietary and confidential, internal tool of Ravenhammer Research Inc. Every source file carries the copyright header; see `LICENSE`. Do not add code that implies redistribution rights.

## Commands

```sh
pio run                                      # build S3 firmware (must pass)
pio run -e esp32c6-generic                   # build dual-bus C6
pio run -e esp32c5-generic                   # build dual-bus C5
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
- `espressif/toolchain-riscv32-esp` -> `/home/can/toolchains/riscv32-esp-stub` in the S3 env (unused ULP toolchain there), but the C6/C5 envs point it at `/home/can/toolchains/riscv32-esp`: unpack Espressif's **Linux** `toolchain-riscv32-esp` for ESP-IDF 5.5 there (same linux64 trick as Xtensa) before building those envs on FreeBSD. Nobody else builds this on FreeBSD; these overrides exist for Paige's machine - keep them working, don't optimize for hypothetical FreeBSD users.
- Platform pins: S3/C6 `espressif32@6.13.0` (ESP-IDF 5.5.3), C5 pioarduino `55.03.39` (ESP-IDF 5.5.4, official platform only gained C5 at 9.0/IDF 6.1). Unpinning breaks the FreeBSD toolchain match. Known wart (2026-12-23, Linux VM, PlatformIO 6.2.0, fresh core+venv): the C5 pio env dies in the platform builder with `ModuleNotFoundError: No module named 'SCons.Tool.FortranCommon'` before compiling anything; the same source compiles/links for ESP32-C5 under direct ESP-IDF 5.5.4 CMake. If that bites on FreeBSD too, it is the pioarduino/SCons packaging, not the firmware.
- `platformio/toolchain-esp32ulp` -> `/home/can/toolchains/esp32ulp-stub`
- `espressif/tool-xtensa-esp-elf-gdb` -> `/home/can/toolchains/gdb-stub`
- `espressif/tool-riscv32-esp-elf-gdb` -> `/home/can/toolchains/riscv-gdb-stub`

`intelhex` and `pyserial` must be importable by `/usr/local/bin/python3.11` (the interpreter behind the `pio` launcher). Do not delete the `platform_packages` block on this machine.

## ESP-IDF configuration

- Generated configs are `sdkconfig.<env>` (not source - never commit them).
- Defaults live in `sdkconfig.defaults` (common) plus `sdkconfig.defaults.esp32s3/.esp32c6/.esp32c5` (ESP-IDF appends the target file). Only applied when the generated file is absent: after editing defaults, delete `sdkconfig.<env>` and rebuild.
- Bus count/pins/groups/bitrates/LED GPIO are Kconfig (`src/Kconfig.projbuild`, menu "CanBridge"), not `#define`s. Default pins bus A GPIO4/5, bus B GPIO6/7; LED GPIO38 on S3, -1 (none) generic C5/C6.

## Protocol

The serial protocol is defined in `src/serial.h` and mirrored in `cli/canbridge/protocol.py`. When changing the wire format, update **both** sides and keep the CAN event layout (direction, uptime, origin MAC, 14-byte CAN frame) in sync.

## Hardware facts that affect code

- **GPIO35/36/37 are reserved** by the octal PSRAM - never use them.
- Native USB is on **GPIO19/20**; the S3 CAN transceiver is wired to **GPIO4 (TX) / GPIO5 (RX)** (bus A defaults).
- **CAN**: the chip has the TWAI controller, but the board has **no transceiver** - CAN code only makes sense with external hardware on the bus.
- Flash on this unit is **8 MB** (verified with `esptool.py flash_id`) and the app partition is 3 MB (`partitions.csv`).
- The factory demo firmware is overwritten once this project is flashed; there is nothing to preserve.

## Conventions

- Keep configuration in `sdkconfig.defaults` (ESP-IDF kconfig), not scattered `#define`s.
- Use `ESP_LOGx` with a per-file `TAG`; log output reaches the host as framed events (`serial.c` installs the vprintf hook).
- The `main` component is `src/`; add files to `src/CMakeLists.txt` when adding sources.
- Format C/C++ sources with `clang-format -i` (rules in `.clang-format`) before committing.
- Never commit `.pio/` or `sdkconfig.<env>` (see `.gitignore`).
- Host tests: `cmake -S tests/host -B /tmp/cb-host && cmake --build /tmp/cb-host && /tmp/cb-host/test_route` and `python3 -m unittest discover -s cli/tests`.
