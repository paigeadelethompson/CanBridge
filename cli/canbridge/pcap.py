# Copyright (c) 2026 Ravenhammer Research Inc. All rights reserved.
# Proprietary and confidential - internal tool of Ravenhammer Research Inc.
# Unauthorized use, copying or distribution is prohibited. See LICENSE.

"""pcap/pcapng reader and writer for CAN frames (SocketCAN link type 227)."""

from __future__ import annotations

import struct
import time
from dataclasses import dataclass
from typing import Iterator, Optional

LINKTYPE_CAN_SOCKETCAN = 227

CAN_EFF_FLAG = 0x80000000
CAN_RTR_FLAG = 0x40000000

PCAP_MAGIC = 0xA1B2C3D4
PCAP_HEADER = struct.Struct("<IHHiIII")
RECORD_HEADER = struct.Struct("<IIII")
CAN_FRAME = struct.Struct("<IBBBB8s")  # can_id, dlc, pad, res0, len8_dlc, data

PCAPNG_SHB = 0x0A0D0D0A
PCAPNG_IDB = 0x00000001
PCAPNG_EPB = 0x00000006
PCAPNG_BOM = 0x1A2B3C4D

OPT_ENDOFOPT = 0
OPT_COMMENT = 1
OPT_IF_NAME = 2
OPT_IF_DESCRIPTION = 3
OPT_IF_TSRESOL = 9


@dataclass
class CanRecord:
    can_id: int
    data: bytes
    extended: bool
    rtr: bool
    timestamp: float
    origin: bytes = b""  # MAC of the bridging node, empty for local frames
    origin_name: str = ""
    bus: int = 0  # 0 = bus A, 1 = bus B, 0xFF = radio/unknown


def _pad4(value: bytes) -> bytes:
    return value + b"\x00" * ((-len(value)) % 4)


def _option(code: int, value: bytes) -> bytes:
    return struct.pack("<HH", code, len(value)) + _pad4(value)


def _block(block_type: int, body: bytes) -> bytes:
    body = _pad4(body)
    total = 12 + len(body)
    return struct.pack("<II", block_type, total) + body + struct.pack("<I", total)


class PcapWriter:
    def __init__(self, path: str) -> None:
        self._file = open(path, "wb")
        self._file.write(
            PCAP_HEADER.pack(PCAP_MAGIC, 2, 4, 0, 0, 65535, LINKTYPE_CAN_SOCKETCAN)
        )

    def write(
        self,
        can_id: int,
        data: bytes = b"",
        extended: bool = False,
        rtr: bool = False,
        timestamp: float | None = None,
        origin: bytes = b"",
        origin_name: str = "",
        bus: int = 0,
    ) -> None:
        # origin/origin_name are accepted for API parity with PcapngWriter but
        # classic pcap has nowhere to store them.
        ts = time.time() if timestamp is None else timestamp
        sec = int(ts)
        usec = int((ts - sec) * 1_000_000)

        raw_id = can_id & (0x1FFFFFFF if extended else 0x7FF)
        if extended:
            raw_id |= CAN_EFF_FLAG
        if rtr:
            raw_id |= CAN_RTR_FLAG

        dlc = min(len(data), 8)
        payload = CAN_FRAME.pack(raw_id, dlc, 0, 0, dlc, bytes(data[:8]).ljust(8, b"\x00"))
        self._file.write(RECORD_HEADER.pack(sec, usec, len(payload), len(payload)))
        self._file.write(payload)

    def close(self) -> None:
        self._file.close()

    def __enter__(self) -> "PcapWriter":
        return self

    def __exit__(self, *exc) -> None:
        self.close()


class PcapngWriter:
    """pcapng writer: one interface per originating bridge node.

    Local frames go to an interface named "local"; frames bridged in from
    another ESP node get their own interface named after that node (or its
    MAC), so Wireshark shows where each CAN frame came from - without
    touching the CAN frame itself.
    """

    def __init__(self, path: str) -> None:
        self._file = open(path, "wb")
        self._interfaces: dict[tuple, int] = {}
        body = struct.pack("<IHHq", PCAPNG_BOM, 1, 0, -1) + _option(OPT_ENDOFOPT, b"")
        self._file.write(_block(PCAPNG_SHB, body))

    def _interface(self, origin: bytes, origin_name: str, bus: int = 0) -> int:
        key = (bytes(origin), bus)
        if key in self._interfaces:
            return self._interfaces[key]
        index = len(self._interfaces)
        self._interfaces[key] = index
        suffix = "-b" if bus == 1 else "-a" if bus == 0 else ""

        if origin:
            mac = ":".join(f"{b:02x}" for b in origin)
            name = (origin_name or mac) + suffix
            description = mac
        else:
            name = "local" + suffix
            description = "local CAN bus " + ("B" if bus == 1 else "A")

        options = (
            _option(OPT_IF_NAME, name.encode())
            + _option(OPT_IF_DESCRIPTION, description.encode())
            + _option(OPT_ENDOFOPT, b"")
        )
        body = struct.pack("<HHI", LINKTYPE_CAN_SOCKETCAN, 0, 65535) + options
        self._file.write(_block(PCAPNG_IDB, body))
        return index

    def write(
        self,
        can_id: int,
        data: bytes = b"",
        extended: bool = False,
        rtr: bool = False,
        timestamp: float | None = None,
        origin: bytes = b"",
        origin_name: str = "",
        bus: int = 0,
    ) -> None:
        ts = time.time() if timestamp is None else timestamp
        iface = self._interface(bytes(origin), origin_name, bus)

        raw_id = can_id & (0x1FFFFFFF if extended else 0x7FF)
        if extended:
            raw_id |= CAN_EFF_FLAG
        if rtr:
            raw_id |= CAN_RTR_FLAG

        dlc = min(len(data), 8)
        payload = CAN_FRAME.pack(raw_id, dlc, 0, 0, dlc, bytes(data[:8]).ljust(8, b"\x00"))
        ticks = int(ts * 1_000_000)
        origin_text = ":".join(f"{b:02x}" for b in origin) if origin else "local"
        bus_text = "b" if bus == 1 else "a" if bus == 0 else "radio"
        options = _option(
            OPT_COMMENT, f"src={origin_text}/{bus_text}".encode()
        ) + _option(
            OPT_ENDOFOPT, b""
        )
        body = (
            struct.pack(
                "<IIIII",
                iface,
                (ticks >> 32) & 0xFFFFFFFF,
                ticks & 0xFFFFFFFF,
                len(payload),
                len(payload),
            )
            + _pad4(payload)
            + options
        )
        self._file.write(_block(PCAPNG_EPB, body))

    def close(self) -> None:
        self._file.close()

    def __enter__(self) -> "PcapngWriter":
        return self

    def __exit__(self, *exc) -> None:
        self.close()


class PcapReader:
    """Iterate CAN frames from a pcap or pcapng file (SocketCAN link type)."""

    def __init__(self, path: str) -> None:
        self._file = open(path, "rb")
        magic = self._file.read(4)
        self._pcapng = magic == b"\x0a\x0d\x0d\x0a"
        if self._pcapng:
            self._init_pcapng()
        else:
            self._init_pcap(magic)

    def _init_pcap(self, magic: bytes) -> None:
        if magic == b"\xd4\xc3\xb2\xa1":  # written on a little-endian host
            self._endian = "<"
        elif magic == b"\xa1\xb2\xc3\xd4":  # written on a big-endian host
            self._endian = ">"
        elif magic in (b"\x4d\x3c\xb2\xa1", b"\xa1\xb2\x3c\x4d"):
            raise ValueError("nanosecond-resolution pcap is not supported")
        else:
            raise ValueError("not a pcap or pcapng file")

        rest = self._file.read(PCAP_HEADER.size - 4)
        if len(rest) < PCAP_HEADER.size - 4:
            raise ValueError("truncated pcap header")
        _, major, _, _, _, _, linktype = struct.unpack(
            self._endian + "IHHiIII", magic + rest
        )
        if major != 2:
            raise ValueError(f"unsupported pcap version {major}")
        if linktype != LINKTYPE_CAN_SOCKETCAN:
            raise ValueError(
                f"unsupported link type {linktype} (expected {LINKTYPE_CAN_SOCKETCAN}, CAN)"
            )

        self._record = struct.Struct(self._endian + "IIII")
        self._can = struct.Struct(self._endian + "IBBBB8s")

    def _init_pcapng(self) -> None:
        rest = self._file.read(8)  # block total length + byte order magic
        if len(rest) < 8:
            raise ValueError("truncated pcapng header")
        if rest[4:] == b"\x4d\x3c\x2b\x1a":
            self._endian = "<"
        elif rest[4:] == b"\x1a\x2b\x3c\x4d":
            self._endian = ">"
        else:
            raise ValueError("not a pcapng file")
        total = struct.unpack(self._endian + "I", rest[:4])[0]
        if total < 28:
            raise ValueError("invalid pcapng section header")
        self._file.read(total - 12)  # rest of the section header block
        self._can = struct.Struct(self._endian + "IBBBB8s")

    def _decode_can(self, payload: bytes, timestamp: float) -> Optional[CanRecord]:
        if len(payload) < self._can.size:
            return None
        raw_id, dlc, _, _, _, data = self._can.unpack_from(payload)
        extended = bool(raw_id & CAN_EFF_FLAG)
        rtr = bool(raw_id & CAN_RTR_FLAG)
        can_id = raw_id & (0x1FFFFFFF if extended else 0x7FF)
        return CanRecord(
            can_id=can_id,
            data=data[: min(dlc, 8)],
            extended=extended,
            rtr=rtr,
            timestamp=timestamp,
        )

    def __iter__(self) -> Iterator[CanRecord]:
        if self._pcapng:
            yield from self._iter_pcapng()
        else:
            yield from self._iter_pcap()

    def _iter_pcap(self) -> Iterator[CanRecord]:
        while True:
            record = self._file.read(self._record.size)
            if len(record) < self._record.size:
                return
            sec, usec, incl_len, _ = self._record.unpack(record)
            payload = self._file.read(incl_len)
            if len(payload) < incl_len:
                return
            decoded = self._decode_can(payload, sec + usec / 1_000_000)
            if decoded:
                yield decoded

    def _parse_options(self, options: bytes) -> dict:
        result = {}
        pos = 0
        while pos + 4 <= len(options):
            code, length = struct.unpack_from(self._endian + "HH", options, pos)
            pos += 4
            value = options[pos : pos + length]
            pos += length + ((-length) % 4)
            if code == OPT_ENDOFOPT:
                break
            result[code] = value
        return result

    def _iter_pcapng(self) -> Iterator[CanRecord]:
        interfaces: list[tuple[int, float, str, str]] = []
        while True:
            head = self._file.read(8)
            if len(head) < 8:
                return
            block_type, total = struct.unpack(self._endian + "II", head)
            if total < 12:
                return
            rest = self._file.read(total - 8)
            if len(rest) < total - 8:
                return
            body = rest[:-4]  # strip the trailing total length

            if block_type == PCAPNG_SHB:
                if body[:4] == b"\x4d\x3c\x2b\x1a":
                    self._endian = "<"
                elif body[:4] == b"\x1a\x2b\x3c\x4d":
                    self._endian = ">"
                else:
                    return
                self._can = struct.Struct(self._endian + "IBBBB8s")
                interfaces = []
            elif block_type == PCAPNG_IDB:
                linktype, _, _ = struct.unpack_from(self._endian + "HHI", body, 0)
                opts = self._parse_options(body[8:])
                tsresol = 1e-6
                if opts.get(OPT_IF_TSRESOL):
                    raw = opts[OPT_IF_TSRESOL][0]
                    tsresol = 2.0 ** -(raw & 0x7F) if raw & 0x80 else 10.0 ** -raw
                name = opts.get(OPT_IF_NAME, b"").decode("utf-8", "replace")
                desc = opts.get(OPT_IF_DESCRIPTION, b"").decode("utf-8", "replace")
                interfaces.append((linktype, tsresol, name, desc))
            elif block_type == PCAPNG_EPB:
                iface, ts_high, ts_low, caplen, _ = struct.unpack_from(
                    self._endian + "IIIII", body, 0
                )
                if iface >= len(interfaces):
                    continue
                linktype, tsresol, name, desc = interfaces[iface]
                if linktype != LINKTYPE_CAN_SOCKETCAN:
                    continue
                timestamp = ((ts_high << 32) | ts_low) * tsresol
                decoded = self._decode_can(body[20 : 20 + caplen], timestamp)
                if decoded:
                    decoded.origin_name = (
                        "" if name.startswith("local") else name
                    )
                    if name.endswith("-b"):
                        decoded.bus = 1
                    elif name.endswith("-a"):
                        decoded.bus = 0
                    if desc.count(":") == 5:
                        try:
                            decoded.origin = bytes(int(byte, 16) for byte in desc.split(":"))
                        except ValueError:
                            pass
                    # per-packet comment written by PcapngWriter: src=<mac|local>
                    options = self._parse_options(
                        body[20 + caplen + ((-caplen) % 4) :]
                    )
                    comment = options.get(OPT_COMMENT, b"").decode("utf-8", "replace")
                    if comment.startswith("src="):
                        value = comment[4:]
                        if "/" in value:
                            value, bus_text = value.rsplit("/", 1)
                            decoded.bus = {"a": 0, "b": 1}.get(bus_text, 0xFF)
                        if value == "local":
                            decoded.origin = b""
                            decoded.origin_name = ""
                        elif value.count(":") == 5:
                            try:
                                decoded.origin = bytes(int(byte, 16) for byte in value.split(":"))
                            except ValueError:
                                pass
                    yield decoded

    def close(self) -> None:
        self._file.close()

    def __enter__(self) -> "PcapReader":
        return self

    def __exit__(self, *exc) -> None:
        self.close()
