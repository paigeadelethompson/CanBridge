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
poetry run canbridge dump -o bus.pcapng      # quiet by default
poetry run canbridge dump --display         # print frames instead
poetry run canbridge inject 123#DEADBEEF     # candump syntax, local bus only
poetry run canbridge inject 123#DEADBEEF --scope all   # also to every bridge
poetry run canbridge inject 12345678#R       # 8 hex digits = extended id, R = remote frame
poetry run canbridge inject -f bus.pcap      # replay a pcap file
poetry run canbridge shell                  # IPython with scapy preloaded
poetry run canbridge stats
poetry run canbridge reboot
```

The port can also be set with the `CANBRIDGE_PORT` environment variable. If
omitted, the CLI tries to pick the CH343/Espressif port automatically.

`inject --scope local` (the default) only puts the frames on the CAN bus of the
connected device. `--scope all` additionally forwards them over ESP-NOW, so
they appear on the CAN bus behind every other bridge node.

`dump` writes a capture file readable by Wireshark (link type 227, Linux
SocketCAN frames). The default format is **pcapng**, which records the source
node of each frame as a separate capture interface (named by its MAC address) -
the CAN frame itself is never modified. `--format pcap` writes classic pcap for
older tooling. `--all` also records frames bridged in from other buses; by
default only frames seen on the local CAN bus are written. `--no-pcap` disables
file output.

## Example: capture, inspect, modify, replay

```sh
# 1. capture traffic (Ctrl-C to stop)
poetry run canbridge dump -o bus.pcapng

# 2. open the shell - scapy and the pcap helpers are already imported
poetry run canbridge shell
```

```python
# read the capture (plain pcap works the same way)
records = list(PcapReader("bus.pcapng"))
for record in records[:10]:
    print(f"{record.can_id:03X}#{record.data.hex().upper()}  t={record.timestamp:.3f}")

# craft a modified payload with scapy
pkt = CAN(identifier=0x123, data=bytes.fromhex("DEADBEEF"))

# write a capture that 'inject -f' can replay
save_can("modified.pcap", [pkt])

# or take a captured frame, flip the payload and write it back
first = records[0]
save_can("modified.pcap", [(first.can_id, first.data[::-1])])
```

```sh
# 3. replay it - local bus only, or across every bridge
poetry run canbridge inject -f modified.pcap
poetry run canbridge inject -f modified.pcap --scope all
```

Note: scapy's `rdpcap()`/`wrpcap()` do not understand SocketCAN CAN captures
(link type 227). Use the preloaded `PcapReader` / `save_can()` instead - scapy
is still there for crafting the `CAN()` packets.

## Interactive shell

`canbridge shell` starts IPython with these names preloaded:

- `CAN`, `CANFD`, `Packet`, `Raw`, `rdpcap`, `wrpcap` (scapy)
- `PcapWriter`, `PcapngWriter`, `PcapReader` - the SocketCAN capture reader/writers used by this tool
- `save_can(path, packets, format="pcap")` - write scapy CAN packets (or `(id, data)`
  tuples) to a SocketCAN pcap/pcapng file
- `protocol` - the wire protocol module

```python
pkts = [CAN(identifier=0x123, data=b"\xde\xad"), CAN(identifier=0x18FF50E5, flags=4, data=b"\x01")]
save_can("crafted.pcap", pkts)
list(PcapReader("crafted.pcap"))
```
