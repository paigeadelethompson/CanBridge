# CanBridge - CAN bridge / gateway firmware

Firmware and host tooling for a wireless **CAN bridge** and wired **CAN
gateway**:

- **ESP32-S3** (one TWAI controller): one device per CAN bus; every bus in
  the same bridge group becomes one logical bus over ESP-NOW.
- **ESP32-C6 / ESP32-C5** (two TWAI controllers, generic board): one device
  sits on **two** CAN buses at once, gateways frames between them locally,
  and bridges each bus to its own ESP-NOW group.

```
CAN bus A -- node 1 )))  ESP-NOW  ((( node 2 -- CAN bus B

dual node:  CAN bus A --[ TWAI0 ]-- gateway --[ TWAI1 ]-- CAN bus B
                          |                         |
                     ESP-NOW group A           ESP-NOW group B
```

![Bridge topology](docs/img/bridge-topology.svg)

Built with [PlatformIO](https://platformio.org/) + **ESP-IDF 5.5** (firmware) and Python (host CLI). `NXRX` is the product/device string of the Waveshare **ESP32-S3-DEV-KIT-NXRX** board.

## How the bridge works

- No pairing or discovery: every node simply broadcasts over **ESP-NOW** (no router needed). Each bus has its own **group** ID; a radio frame is delivered only to local buses in that group.
- **Group isolation is absolute**: the gateway never carries a radio frame from group A into group B. A frame received on bus A goes to bus B (gateway, if enabled) plus radio group A; a radio frame in group A goes to bus A only (both buses if they share a group).
- Radio traffic is never re-broadcast. Duplicates are dropped by `(origin node, sequence)` plus a directional egress-suppression window (covers two nodes on the same bus, and two dual nodes bridging the same A/B pair). Classic CAN carries no provenance, so an identical legitimate periodic frame inside the suppression window (default 5 ms) can be eaten - there is no way to do better on the wire.
- Egress queues are drop-oldest with per-bus drop counters: a fast bus feeding a slow bus bounds latency instead of queueing stale frames.
- Frames are batched for ~1 ms or until 16 frames, keeping latency low while avoiding one radio packet per CAN frame.
- Each node can run a different CAN bitrate - the bridge is bitrate-transparent (500 kbit/s on one side, 250 kbit/s on the other works).
- Classic CAN 2.0 only on every target. The C5 controllers are CAN-FD capable but run in classic mode; FD frames received on a C5 are dropped and counted.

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

You need a CAN transceiver per bus (one on S3, two on a dual C5/C6 node). Default pins (Kconfig `CANBRIDGE_BUS_*_GPIO`):

| Signal | GPIO |
|---|---|
| Bus A CAN TX (to transceiver TXD/CTX) | `GPIO4` |
| Bus A CAN RX (from transceiver RXD/CRX) | `GPIO5` |
| Bus B CAN TX (C5/C6 only) | `GPIO6` |
| Bus B CAN RX (C5/C6 only) | `GPIO7` |

### Serial ports

Because of the CH343 + CH334 combination, the board enumerates **two independent serial ports** over one USB-C cable:

1. the ESP32-S3's **native USB** (JTAG/serial debug unit),
2. the **CH343 USB-UART** bridge (UART0, GPIO43/44) - this is the port used for flashing and for the bridge protocol.

On Linux these are usually `/dev/ttyACM*` (native) and `/dev/ttyUSB*` (CH343); on FreeBSD `/dev/cuaU*` / `/dev/ttyU*`.

## CAN transceivers

- The **ESP32-S3 chip** contains the **TWAI** CAN controller, but the **board has no CAN transceiver** - add one. TWAI ("Two-Wire Automotive Interface") is just Espressif's name for the CAN controller built into the chip - no extra module to buy, it is already inside the ESP32-S3 you have.
- **WCMCU-230**: CAN transceiver module (typically SN65HVD230, 3.3 V). Check the chip markings: an SN65HVD230 connects directly to the ESP32-S3.

Wiring:

- S3 `GPIO4` -> module `CTX/TXD`, S3 `GPIO5` <- module `CRX/RXD`
- 3.3 V -> VCC, GND -> GND, CAN_H/CAN_L -> bus

![WCMCU-230 wiring](docs/img/wiring-wcmcu230.svg)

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
poetry run canbridge set group-b 2            # dual node: bus B group
poetry run canbridge set bitrate-b 250        # dual node: bus B bitrate
poetry run canbridge set gateway off          # dual node: A<->B gateway
poetry run canbridge mac                    # print the device MAC address
poetry run canbridge dump -o bus.pcapng      # pcapng, quiet; --bus a|b|both
poetry run canbridge dump --format pcap     # classic pcap instead
poetry run canbridge dump --display         # print frames as candump-style lines
poetry run canbridge inject 123#DEADBEEF    # transmit on bus A (--bus b|both for dual)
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
   ...:     src = ":".join(f"{b:02x}" for b in r.origin) or "local"
   ...:     print(f"{r.timestamp:.3f}  {src}  {r.can_id:03X} [{len(r.data)}] {r.data.hex(' ').upper()}")
   ...:
1797692961.478  local  123 [3] 00 11 22
1797692961.478  local  123 [3] 01 11 22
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

Note that scapy's `rdpcap()`/`wrpcap()` do not understand SocketCAN CAN captures - use the preloaded `PcapReader`/`save_can()` instead. The full workflow is in [`cli/README.md`](cli/README.md). `origin` on each record is the ESP-NOW MAC of the bridge node the frame came from - empty for frames seen on this device's own CAN bus.

Capture files written by `dump` use the standard pcap/pcapng encoding for CAN: each record is a Linux **SocketCAN** frame (link type 227) - a 16-byte `struct can_frame` with a 4-byte CAN ID plus flag bits, the DLC and up to 8 data bytes. "SocketCAN" is just the Linux CAN subsystem whose frame layout became the de-facto interchange format; Wireshark and can-utils read it directly. In pcapng captures the source bridge node is recorded too - the origin MAC as the capture interface and as a per-packet `src=<mac>` comment (classic pcap has no field for it). See [`docs/CAN.md`](docs/CAN.md) for the details.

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
│   ├── can.c/.h            # TWAI backends (legacy _v2 S3/C6, node API C5)
│   ├── can_frame.h         # driver-independent classic CAN frame
│   ├── route.c/.h          # pure routing/dedupe logic (host-tested)
│   ├── Kconfig.projbuild   # bus count, pins, defaults
│   ├── link.c/.h           # ESP-NOW broadcast transport, link protocol v2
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
pio run                    # compile (default env: esp32s3-devkit)
pio run -e esp32c6-generic # dual-bus C6
pio run -e esp32c5-generic # dual-bus C5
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

## Notes

- The board ships with Waveshare's factory demo firmware (Wi-Fi scan, BLE, LED strip and button test). **Flashing this project overwrites it** - back up the flash first if you want to keep it.
- Waveshare documentation (schematics, pinout, demo code): <https://docs.waveshare.com/ESP32-S3-DEV-KIT-N8R8>

## License

Proprietary and confidential. Copyright (c) 2026 Ravenhammer Research Inc. - internal tool, all rights reserved. See [LICENSE](LICENSE) for the full terms.
