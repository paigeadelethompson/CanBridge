# Copyright (c) 2026 Ravenhammer Research Inc. All rights reserved.
# Proprietary and confidential - internal tool of Ravenhammer Research Inc.
# Unauthorized use, copying or distribution is prohibited. See LICENSE.

"""Wire protocol shared with the firmware (src/serial.h).

Frame: 0xCB 0x52 | type (1) | length (2, LE) | payload | checksum
checksum = XOR of type, the two length bytes and the payload bytes.
"""

from __future__ import annotations

import struct
from dataclasses import dataclass, field
from typing import Iterator, List, Optional, Tuple

MAGIC = b"\xCB\x52"
MAX_PAYLOAD = 256

# Host -> device
CMD_SET_GROUP = 0x01
CMD_SET_BITRATE = 0x02
CMD_SET_CHANNEL = 0x03
# 0x04 reserved
CMD_GET_INFO = 0x05
CMD_DUMP = 0x06
CMD_INJECT = 0x07
CMD_STATS_RESET = 0x08
CMD_REBOOT = 0x09
CMD_SET_GROUP2 = 0x0A    # u8 bus, u8 group
CMD_SET_BITRATE2 = 0x0B  # u8 bus, u32 LE bitrate
CMD_SET_GATEWAY = 0x0C   # u8 on/off
CMD_INJECT2 = 0x0D       # CAN frame, u8 dest mask
CMD_SET_BUS_EN = 0x0E    # u8 bus, u8 enabled

DEST_BUS_A = 0x1
DEST_BUS_B = 0x2
DEST_RADIO = 0x4
BUS_RADIO = 0xFF

# Device -> host
EVT_INFO = 0x81
EVT_ACK = 0x82
EVT_ERR = 0x83
EVT_CAN = 0x84
EVT_LOG = 0x85

CAN_DIR_LOCAL = 0
CAN_DIR_RADIO = 1

INJECT_SCOPE_LOCAL = 0  # put the frame on the local CAN bus only
INJECT_SCOPE_ALL = 1    # also forward it over ESP-NOW to every bridge node

FLAG_EXTD = 0x01
FLAG_RTR = 0x02

INFO_CONFIG = 1
INFO_STATS = 3
INFO_BUSES = 4

STATS_FIELDS = (
    "local_rx",
    "radio_tx",
    "radio_rx",
    "can_tx",
    "dropped_local",
    "dropped_radio",
    "tx_fail",
    "dedupe",
    "send_fail",
)

CAN_FRAME_STRUCT = "<IBB8s"


def format_mac(mac: bytes) -> str:
    return ":".join(f"{byte:02x}" for byte in mac)


def build_frame(msg_type: int, payload: bytes = b"") -> bytes:
    if len(payload) > MAX_PAYLOAD:
        raise ValueError("payload too long")
    length = struct.pack("<H", len(payload))
    checksum = msg_type ^ length[0] ^ length[1]
    for byte in payload:
        checksum ^= byte
    return MAGIC + bytes([msg_type]) + length + payload + bytes([checksum])


def encode_can(
    can_id: int, data: bytes = b"", extended: bool = False, rtr: bool = False
) -> bytes:
    data = bytes(data[:8])
    if extended:
        can_id &= 0x1FFFFFFF
    else:
        can_id &= 0x7FF
    flags = (FLAG_EXTD if extended else 0) | (FLAG_RTR if rtr else 0)
    return struct.pack(CAN_FRAME_STRUCT, can_id, flags, len(data), data.ljust(8, b"\x00"))


@dataclass
class CanFrame:
    can_id: int
    extended: bool
    rtr: bool
    data: bytes
    direction: int = CAN_DIR_LOCAL
    uptime_ms: int = 0
    origin: bytes = b""  # MAC of the bridging node, empty for local frames
    bus: int = 0  # 0 = bus A, 1 = bus B, 0xFF = radio

    def __str__(self) -> str:
        ident = f"{self.can_id:08X}" if self.extended else f"{self.can_id:03X}"
        payload = "R" if self.rtr else self.data.hex().upper()
        if self.direction == CAN_DIR_LOCAL:
            label = "canB" if self.bus == 1 else "can"
            return f"{label} {ident}#{payload}"
        source = ":".join(f"{b:02x}" for b in self.origin) if self.origin else "?"
        return f"brg {source} {ident}#{payload}"


def decode_can(payload: bytes) -> CanFrame:
    # current layout: dir(1) uptime(4) origin(6) frame(14) bus(1);
    # older firmware sent dir(1) uptime(4) origin(6) frame(14), and the
    # oldest dir(1) uptime(4) frame(14)
    bus = payload[25] if len(payload) >= 26 else None
    if len(payload) >= 25:
        origin = bytes(payload[5:11])
        offset = 11
    elif len(payload) >= 19:
        origin = b""
        offset = 5
    else:
        raise ValueError("short CAN event")
    direction = payload[0]
    if bus is None:
        bus = BUS_RADIO if direction == CAN_DIR_RADIO else 0
    uptime = struct.unpack_from("<I", payload, 1)[0]
    can_id, flags, dlc, data = struct.unpack_from(CAN_FRAME_STRUCT, payload, offset)
    return CanFrame(
        can_id=can_id,
        extended=bool(flags & FLAG_EXTD),
        rtr=bool(flags & FLAG_RTR),
        data=data[: min(dlc, 8)],
        direction=direction,
        uptime_ms=uptime,
        origin=origin,
        bus=bus,
    )


class FrameParser:
    """Incremental stream parser: feed bytes, get (type, payload) pairs."""

    def __init__(self) -> None:
        self._buf = bytearray()

    def feed(self, data: bytes) -> Iterator[Tuple[int, bytes]]:
        self._buf.extend(data)
        while True:
            start = self._buf.find(MAGIC)
            if start < 0:
                # keep the last byte, it may be the first magic byte
                del self._buf[: max(0, len(self._buf) - 1)]
                return
            if start:
                del self._buf[:start]
            if len(self._buf) < 5:
                return
            msg_type = self._buf[2]
            length = self._buf[3] | (self._buf[4] << 8)
            if length > MAX_PAYLOAD:
                del self._buf[:2]
                continue
            total = 5 + length + 1
            if len(self._buf) < total:
                return
            payload = bytes(self._buf[5 : 5 + length])
            checksum = msg_type ^ self._buf[3] ^ self._buf[4]
            for byte in payload:
                checksum ^= byte
            if checksum != self._buf[total - 1]:
                del self._buf[:2]
                continue
            del self._buf[:total]
            yield msg_type, payload


@dataclass
class DeviceInfo:
    """Structured INFO snapshot; text output is a CLI concern."""

    mac: bytes = b""
    group: int = 0
    bitrate: int = 0
    channel: int = 0
    stats: dict = field(default_factory=dict)
    can_state: int = 0
    tx_err: int = 0
    rx_err: int = 0
    bus_err: int = 0
    bus_count: int = 1
    gateway: bool = False
    buses: list = field(default_factory=list)  # per-bus dicts, INFO kind 4
    suppressed: int = 0

    def apply(self, payload: bytes) -> bool:
        if not payload:
            return False
        kind = payload[0]
        if kind == INFO_CONFIG and len(payload) >= 13:
            self.group = payload[1]
            self.bitrate = struct.unpack_from("<I", payload, 2)[0]
            self.channel = payload[6]
            self.mac = bytes(payload[7:13])
        elif kind == INFO_STATS and len(payload) >= 50:
            values = struct.unpack_from("<9I", payload, 1)
            self.stats = dict(zip(STATS_FIELDS, values))
            self.can_state = payload[37]
            self.tx_err, self.rx_err, self.bus_err = struct.unpack_from("<3I", payload, 38)
        elif kind == INFO_BUSES and len(payload) >= 3:
            self.bus_count = payload[1]
            self.gateway = bool(payload[2])
            self.buses = []
            offset = 3
            for _ in range(self.bus_count):
                if offset + 39 > len(payload):
                    break
                group = payload[offset]
                bitrate = struct.unpack_from("<I", payload, offset + 1)[0]
                enabled = bool(payload[offset + 5])
                state = payload[offset + 6]
                values = struct.unpack_from("<8I", payload, offset + 7)
                keys = ("tx_err", "rx_err", "bus_err", "rx", "tx", "drop",
                        "gateway_fwd", "radio_fwd")
                bus = dict(zip(keys, values))
                bus.update(group=group, bitrate=bitrate, enabled=enabled, state=state)
                self.buses.append(bus)
                offset += 39
            if offset + 4 <= len(payload):
                self.suppressed = struct.unpack_from("<I", payload, offset)[0]
        else:
            return False
        return True

    def format(self) -> str:
        lines = [
            f"group={self.group}",
            f"bitrate={self.bitrate}",
            f"channel={self.channel}",
            f"mac={format_mac(self.mac)}",
        ]
        if self.stats:
            stats = " ".join(f"{key}:{value}" for key, value in self.stats.items())
            lines.append(f"stats={stats}")
        lines.append(
            f"can_state={self.can_state} tx_err={self.tx_err} rx_err={self.rx_err} "
            f"bus_err={self.bus_err}"
        )
        if self.buses:
            lines.append(f"buses={self.bus_count} gateway={int(self.gateway)} "
                         f"suppressed={self.suppressed}")
            for index, bus in enumerate(self.buses):
                label = "AB"[index] if index < 2 else str(index)
                lines.append(
                    f"bus{label} group={bus['group']} bitrate={bus['bitrate']} "
                    f"enabled={int(bus['enabled'])} state={bus['state']} "
                    f"rx={bus['rx']} tx={bus['tx']} drop={bus['drop']} "
                    f"gateway_fwd={bus['gateway_fwd']} radio_fwd={bus['radio_fwd']} "
                    f"tx_err={bus['tx_err']} rx_err={bus['rx_err']} bus_err={bus['bus_err']}"
                )
        return "\n".join(lines)
