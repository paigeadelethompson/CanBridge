# ESP32-S3-DEV-KIT-NXRX - CAN bridge firmware

Firmware and host tooling that turn several ESP32-S3 dev kits into a wireless **CAN bridge**: each device sits on one CAN bus, and every bus in the same bridge group becomes one logical bus.

```
CAN bus A -- node 1 )))  ESP-NOW  ((( node 2 -- CAN bus B
                                  ((( node 3 -- CAN bus C
```

![Bridge topology](docs/img/bridge-topology.svg)

Built with [PlatformIO](https://platformio.org/) + **ESP-IDF 5.5** (firmware) and Python (host CLI). `NXRX` is the product/device string of the Waveshare **ESP32-S3-DEV-KIT-NXRX** board.

## How the bridge works

- No pairing or discovery: every node simply broadcasts over **ESP-NOW** (no router needed). Nodes with the same **group** ID (and Wi-Fi channel) accept each other's frames.
- A frame received on a node's CAN bus is broadcast in a batch and written to the CAN bus of every other node. Radio traffic is never re-broadcast, so there are no loops no matter how many nodes are around.
- Duplicates are dropped by `(origin node, sequence)` plus a short content-hash window (covers two nodes on the same bus).
- Frames are batched for ~1 ms or until 16 frames, keeping latency low while avoiding one radio packet per CAN frame.
- Each node can run a different CAN bitrate - the bridge is bitrate-transparent (500 kbit/s on one side, 250 kbit/s on the other works).
- The ESP32-S3 TWAI controller handles classic CAN 2.0 (not CAN-FD).

## Hardware

| | |
|---|---|
| MCU | ESP32-S3, Xtensa LX7 **dual-core @ 240 MHz** |
| Memory | 512 KB SRAM (TCM), 384 KB ROM |
| PSRAM | **8 MB, octal SPI** (confirmed by the boot log) |
| Flash | **8 MB** (verified with `esptool flash_id`) |
| Wireless | 2.4 GHz Wi-Fi (802.11 b/g/n) + Bluetooth LE 5 |
| USB | single USB-C, via **CH343** USB-UART + **CH334** USB hub |
| GPIO | pin-compatible with the Espressif ESP32-S3-DevKitC-1 |
| Form | castellated module edges, can be soldered onto a carrier board |

You need **one device per CAN bus** and a CAN transceiver on each. The firmware uses:

| Signal | GPIO |
|---|---|
| CAN TX (to transceiver TXD/CTX) | `GPIO4` |
| CAN RX (from transceiver RXD/CRX) | `GPIO5` |

### Serial ports

Because of the CH343 + CH334 combination, the board enumerates **two independent serial ports** over one USB-C cable:

1. the ESP32-S3's **native USB** (JTAG/serial debug unit),
2. the **CH343 USB-UART** bridge (UART0, GPIO43/44) - this is the port used for flashing and for the bridge protocol.

On Linux these are usually `/dev/ttyACM*` (native) and `/dev/ttyUSB*` (CH343); on FreeBSD `/dev/cuaU*` / `/dev/ttyU*`.

## CAN transceivers

- The **ESP32-S3 chip** contains the **TWAI** CAN controller, but the **board has no CAN transceiver** - add one and terminate the bus (120 Ω at each end).
- **HW-184**: MCP2515 CAN controller + TJA1050 transceiver on SPI, designed for 5 V systems.
- **WCMCU-230**: CAN transceiver module (typically SN65HVD230, 3.3 V). Check the chip markings: an SN65HVD230 connects directly to the ESP32-S3.

Wiring options:

1. **WCMCU-230 as the transceiver (if SN65HVD230, 3.3 V)** - recommended:
   - S3 `GPIO4` -> module `CTX/TXD`, S3 `GPIO5` <- module `CRX/RXD`
   - 3.3 V -> VCC, GND -> GND, CAN_H/CAN_L -> bus
2. **HW-184 as an SPI CAN controller** (a second, independent CAN channel): the module is 5 V, so level-shift the SPI lines (5 V MISO needs a divider).
3. **HW-184 only as a TJA1050 transceiver**: possible, but the TJA1050 is 5 V - its RXD output needs a level shifter/divider before the S3. Prefer the WCMCU-230.

![WCMCU-230 wiring](docs/img/wiring-wcmcu230.svg)

![HW-184 wiring](docs/img/wiring-hw184.svg)

![CAN termination](docs/img/termination.svg)

More detail and pin tables: [docs/WIRING.md](docs/WIRING.md).

### Pin caveats

- **GPIO35 / GPIO36 / GPIO37 are not usable**: they are consumed by the octal PSRAM (header pins 28/29/30 are NC).
- The native USB uses **GPIO19 (D-) / GPIO20 (D+)**.

## Host CLI

The device has no REPL; everything is driven from the Python CLI in [`cli/`](cli/README.md) over the CH343 serial port:

```sh
cd cli
poetry install

poetry run canbridge info                     # config, counters, CAN state
poetry run canbridge set group 2              # bridge group
poetry run canbridge set bitrate 250          # kbit/s, or 'auto'
poetry run canbridge set channel 6            # Wi-Fi channel 1..13
poetry run canbridge mac                    # print the device MAC address
poetry run canbridge dump -o bus.pcapng      # pcapng (SocketCAN frames), quiet by default
poetry run canbridge dump --format pcap     # classic pcap instead
poetry run canbridge dump --display         # print frames as candump-style lines
poetry run canbridge inject 123#DEADBEEF    # transmit a frame on the local CAN bus
poetry run canbridge inject 123#DEADBEEF --scope all  # ...and to every bridge node
poetry run canbridge inject -f bus.pcap     # replay a pcap file onto the bus
poetry run canbridge shell                 # IPython with scapy + pcap helpers preloaded
poetry run canbridge stats
poetry run canbridge reboot
```

Use `--port /dev/cuaU2` (or `CANBRIDGE_PORT`) if the port is not auto-detected.

Capture, tweak and replay:

```sh
poetry run canbridge dump -o bus.pcapng      # 1. capture
poetry run canbridge shell                   # 2. inspect / craft (scapy preloaded)
```

```python
In [1]: from collections import Counter

In [2]: records = list(PcapReader("bus.pcapng"))

In [3]: Counter(f"{r.can_id:03X}" for r in records).most_common()
Out[3]: [('123', 5), ('456', 5)]

In [4]: for r in records:
   ...:     if r.can_id == 0x123:
   ...:         print(f"{r.timestamp:.3f}  {r.can_id:03X} [{len(r.data)}] {r.data.hex(' ').upper()}")
   ...:
1797692961.478  123 [3] 00 11 22
1797692961.478  123 [3] 01 11 22
...

In [5]: pkt = CAN(identifier=0x123, data=b"\xde\xad\xbe\xef")

In [6]: pkt.show()
###[ CAN ]###
  flags     =
  identifier= 0x123
  length    = None
  reserved  = 0
  data      = b'\xde\xad\xbe\xef'

In [7]: ext = CAN(identifier=0x18FF50E5, flags=4, data=b"\x01")

In [8]: ext.show()
###[ CAN ]###
  flags     = extended
  identifier= 0x18ff50e5
  length    = None
  reserved  = 0
  data      = b'\x01'

In [9]: save_can("modified.pcap", [pkt, ext])

In [10]: save_can("modified.pcap", [(r.can_id, r.data[:1] + b"\x00" + r.data[2:]) for r in records if r.can_id == 0x123])

In [11]: list(PcapReader("modified.pcap"))[:2]
Out[11]:
[CanRecord(can_id=291, data=b'\x00\x00"', extended=False, rtr=False, timestamp=1797692963.136481),
 CanRecord(can_id=291, data=b'\x01\x00"', extended=False, rtr=False, timestamp=1797692963.136486)]
```

```sh
poetry run canbridge inject -f modified.pcap --scope all   # 3. replay
```

Note that scapy's `rdpcap()`/`wrpcap()` do not understand SocketCAN CAN captures - use the preloaded `PcapReader`/`save_can()` instead. The full workflow is in [`cli/README.md`](cli/README.md).

Capture files written by `dump` use the standard pcap/pcapng encoding for CAN: each record is a Linux **SocketCAN** frame (link type 227) - a 16-byte `struct can_frame` with a 4-byte CAN ID plus flag bits, the DLC and up to 8 data bytes. "SocketCAN" is just the Linux CAN subsystem whose frame layout became the de-facto interchange format; Wireshark and can-utils read it directly. See [`docs/CAN.md`](docs/CAN.md) for the details.

The device protocol (framed binary over UART, 115200 8N1) is defined in [`src/serial.h`](src/serial.h) and mirrored by [`cli/canbridge/protocol.py`](cli/canbridge/protocol.py).

## Project layout

```
.
├── platformio.ini          # env: board, framework, toolchain overrides
├── CMakeLists.txt          # ESP-IDF project entry (generated by PlatformIO)
├── partitions.csv          # 3 MB app partition
├── sdkconfig.defaults      # ESP-IDF kconfig defaults (PSRAM, flash, FreeRTOS tick)
├── src
│   ├── CMakeLists.txt      # registers the "main" component
│   ├── main.c              # app entry: init modules, start tasks
│   ├── config.c/.h         # NVS-backed settings
│   ├── can.c/.h            # TWAI driver, bitrate auto-detect, error recovery
│   ├── link.c/.h           # ESP-NOW broadcast transport, group filter
│   ├── bridge.c/.h         # routing, batching, dedupe, counters
│   └── serial.c/.h         # framed binary protocol over UART0
├── cli
│   ├── pyproject.toml      # poetry package "canbridge"
│   └── canbridge
│       ├── protocol.py     # wire format, shared with src/serial.h
│       ├── device.py       # serial transport and device API
│       ├── pcap.py         # pcap/pcapng reader and writer (SocketCAN)
│       └── cli.py          # argparse entry point
├── docs
│   ├── CAN.md              # CAN bus background notes
│   ├── ESP-NOW.md          # ESP-NOW background notes
│   ├── WIRING.md           # wiring guide (diagrams below)
│   └── img                 # hand-written SVG wiring diagrams
├── .clang-format
├── .gitignore
├── README.md
└── AGENTS.md
```

`sdkconfig.esp32s3-devkit` is generated on the first build - it is not source.

## Build / flash / monitor

```sh
pio run                    # compile
pio run -t upload          # flash over the CH343 port
pio run -t monitor         # raw serial @ 115200 (binary protocol - prefer the CLI)
pio run -t upload -t monitor
```

Pick the port explicitly if several boards are attached:

```sh
pio run -t upload --upload-port /dev/cuaU2
```

To change an ESP-IDF setting permanently, edit `sdkconfig.defaults`, delete `sdkconfig.esp32s3-devkit`, and rebuild.

## Key settings

- **PSRAM** (`sdkconfig.defaults`): `CONFIG_SPIRAM=y`, `CONFIG_SPIRAM_MODE_OCT=y`, `CONFIG_SPIRAM_SPEED_80M=y` - matches the board's 8 MB octal PSRAM.
- **Flash**: 8 MB - `CONFIG_ESPTOOLPY_FLASHSIZE_8MB` in `sdkconfig.defaults` and `board_upload.flash_size` in `platformio.ini`. Verified on the device with `esptool.py flash_id` (the bootloader log's "SPI Flash Size" line reflects the firmware's build config, not the chip).
- **Partitions**: `partitions.csv` gives the app 3 MB (the IDF default is 1 MB, which the Wi-Fi/ESP-NOW firmware nearly filled).
- **FreeRTOS tick**: 1 kHz (`CONFIG_FREERTOS_HZ=1000`) for the 1 ms batching window.
- **Console**: `CONFIG_ESP_CONSOLE_NONE` - UART0 is owned by the bridge protocol, and `ESP_LOG` output is forwarded to the host as framed log events.

## Code style

C sources are formatted with `clang-format` using `.clang-format`:

```sh
clang-format -i src/*.c src/*.h
```

`.pio/` and the generated `sdkconfig.esp32s3-devkit` are git-ignored.

## FreeBSD note

Espressif does not publish FreeBSD builds of the ESP-IDF Xtensa toolchain, so this project uses the **Linux** builds via FreeBSD's Linux compatibility layer (`linux64`):

- `platformio/toolchain-xtensa-esp-elf` -> `/home/can/toolchains/xtensa-esp-elf` (GCC 14.2)
- unused ULP/RISC-V toolchain -> `/home/can/toolchains/riscv32-esp-stub`
- unused ULP toolchain -> `/home/can/toolchains/esp32ulp-stub`
- unused GDB packages -> `/home/can/toolchains/gdb-stub`, `/home/can/toolchains/riscv-gdb-stub`
- `intelhex` and `pyserial` are installed for `/usr/local/bin/python3.11` (the interpreter the `pio` launcher uses)

On Linux/macOS/Windows you can delete the `platform_packages` block and let PlatformIO install the official toolchains.

## Notes

- The board ships with Waveshare's factory demo firmware (Wi-Fi scan, BLE, LED strip and button test). **Flashing this project overwrites it** - back up the flash first if you want to keep it.
- Waveshare documentation (schematics, pinout, demo code): <https://docs.waveshare.com/ESP32-S3-DEV-KIT-N8R8>

## License

Proprietary and confidential. Copyright (c) 2026 Ravenhammer Research Inc. - internal tool, all rights reserved. See [LICENSE](LICENSE) for the full terms.
