# canbridge CLI

Host-side command line tool for the ESP32-S3 CAN bridge firmware. Talks to the
device over the USB serial port (the CH343 port) using the framed binary
protocol defined in `../src/serial.h`.

Dependencies: `pyserial`, plus `ipython` and `scapy` for the interactive shell.

## Install

```sh
cd cli
poetry install        # or: pip install .
```

## Usage

```sh
cd cli
poetry install

poetry run canbridge --port /dev/cuaU2 info
poetry run canbridge set group 2
poetry run canbridge set bitrate 250          # kbit/s, or 'auto'
poetry run canbridge set channel 6            # 1..13
poetry run canbridge set key fade69deaf     # ESP-NOW key (hex, padded to 16 bytes)
poetry run canbridge mac                    # print the device MAC address
poetry run canbridge dump -o bus.pcap        # quiet by default
poetry run canbridge dump --display         # print frames instead
poetry run canbridge inject 123#DEADBEEF     # candump syntax
poetry run canbridge inject 12345678#R       # 8 hex digits = extended id, R = remote frame
poetry run canbridge inject -f bus.pcap      # replay a pcap file onto the bus
poetry run canbridge shell                  # IPython with scapy preloaded
poetry run canbridge stats
poetry run canbridge reboot
```

The port can also be set with the `CANBRIDGE_PORT` environment variable. If
omitted, the CLI tries to pick the CH343/Espressif port automatically.

`dump` writes a capture file readable by Wireshark (link type 227, Linux
SocketCAN frames). The default format is **pcapng**, which records the source
node of each frame as a separate capture interface (named by its MAC address),
with its MAC in the interface description) - the CAN frame itself is never
modified. `--format pcap` writes classic pcap for older tooling. `--all` also
records frames bridged in from other buses; by default only frames seen on the
local CAN bus are written. `--no-pcap` disables file output.

## Interactive shell

`canbridge shell` starts IPython with these names preloaded:

- `CAN`, `CANFD`, `Packet`, `Raw`, `rdpcap`, `wrpcap` (scapy)
- `PcapWriter`, `PcapngWriter`, `PcapReader` - the SocketCAN capture reader/writers used by this tool
- `save_can(path, packets, format="pcap")` - write scapy CAN packets (or `(id, data)`
  tuples) to a SocketCAN pcap/pcapng file
- `protocol` - the wire protocol module

Note that scapy's `wrpcap` does not write valid SocketCAN frames for CAN
packets; use `save_can` for CAN traffic.

```python
pkts = [CAN(identifier=0x123, data=b"\xde\xad"), CAN(identifier=0x18FF50E5, flags=4, data=b"\x01")]
save_can("crafted.pcap", pkts)
list(PcapReader("crafted.pcap"))
```
