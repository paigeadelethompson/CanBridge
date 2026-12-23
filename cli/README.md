# canbridge CLI

Host-side command line tool for the CanBridge firmware (S3 single-bus, C6/C5 dual-bus gateway). Talks to the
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
poetry run canbridge set group-a 2            # per-bus group (dual node)
poetry run canbridge set group-b 3
poetry run canbridge set bitrate-b 250        # per-bus bitrate, kbit/s or 'auto'
poetry run canbridge set gateway off          # A<->B gateway on/off
poetry run canbridge set bus-b off            # disable bus B (routing now, driver on reboot)
poetry run canbridge dump -o bus.pcapng      # quiet; --bus a|b|both
poetry run canbridge dump --display         # print frames instead
poetry run canbridge inject 123#DEADBEEF     # candump syntax, bus A (--bus b|both)
poetry run canbridge inject 123#DEADBEEF --scope all   # also to every bridge
poetry run canbridge inject 12345678#R       # 8 hex digits = extended id, R = remote frame
poetry run canbridge inject -f bus.pcap      # replay a pcap file
poetry run canbridge shell                  # IPython with scapy preloaded
poetry run canbridge stats
poetry run canbridge reboot
```

The port can also be set with the `CANBRIDGE_PORT` environment variable. If
omitted, the CLI tries to pick the CH343/Espressif port automatically.

`inject --scope local` (the default) only puts the frames on the selected
local bus (`--bus a|b|both`, default a). `--scope all` additionally forwards
them over ESP-NOW in bus A's group, so they appear behind every bridge node
in that group.

`dump` writes a capture file readable by Wireshark (link type 227, Linux
SocketCAN frames). The default format is **pcapng**, which records the source
node of each frame as a separate capture interface (named by its MAC address)
and as a per-packet comment (`src=<mac>/a` or `/b` for the origin bus; local
interfaces are `local-a`/`local-b`) - the CAN frame itself is never
modified. Classic `--format pcap` has no metadata fields, so it cannot carry
the source. `--all` also records frames bridged in from other buses; by default
only frames seen on the local CAN bus are written. `--no-pcap` disables file
output.

## Example: capture, inspect, modify, replay

```sh
# 1. capture traffic (Ctrl-C to stop)
poetry run canbridge dump -o bus.pcapng

# 2. open the shell - scapy and the pcap helpers are already imported
poetry run canbridge shell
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
# 3. replay it - local bus only, or across every bridge
poetry run canbridge inject -f modified.pcap
poetry run canbridge inject -f modified.pcap --scope all
```

Note: scapy's `rdpcap()`/`wrpcap()` do not understand SocketCAN CAN captures
(link type 227). Use the preloaded `PcapReader` / `save_can()` instead - scapy
is still there for crafting the `CAN()` packets.

`origin` on each record is the ESP-NOW MAC of the bridge node the frame came
from - empty for frames seen on this device's own CAN bus.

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
