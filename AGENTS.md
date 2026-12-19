# AGENTS.md

Guidance for AI agents working in this repository.

## What this is

A minimal PlatformIO + **ESP-IDF** project for the Waveshare **ESP32-S3-DEV-KIT-NXRX** (ESP32-S3-WROOM-1, 8 MB octal PSRAM, 4 MB flash, Wi-Fi + BLE 5). `src/main.c` only logs hardware info and a heartbeat; it is a starting point, not a product.

## Commands

```sh
pio run                 # build (must pass before finishing any change)
pio run -t upload       # flash
pio run -t monitor      # 115200 8N1 console
```

- Upload/monitor normally use the **CH343** port (`/dev/cuaU*` on FreeBSD, `/dev/ttyUSB*` on Linux). The other port is the S3 native USB.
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

## Hardware facts that affect code

- **GPIO35/36/37 are reserved** by the octal PSRAM - never use them.
- Native USB is on **GPIO19/20**.
- **CAN**: the chip has the TWAI controller, but the board has **no transceiver** - CAN code only makes sense with external hardware on the bus.
- Flash on this unit is **4 MB**. Do not raise it without verifying with `esptool.py flash_id`.
- The factory demo firmware is overwritten once this project is flashed; there is nothing to preserve.

## Conventions

- Keep configuration in `sdkconfig.defaults` (ESP-IDF kconfig), not scattered `#define`s.
- Use `ESP_LOGx` with a per-file `TAG`, not `printf`.
- The `main` component is `src/`; add files to `src/CMakeLists.txt` when adding sources.
- Format C/C++ sources with `clang-format -i` (rules in `.clang-format`) before committing.
- Never commit `.pio/` or `sdkconfig.esp32s3-devkit` (see `.gitignore`).
