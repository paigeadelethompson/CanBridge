"""Minimal pcap reader/writer for CAN frames (LINKTYPE_CAN_SOCKETCAN, link type 227)."""

from __future__ import annotations

import struct
import time
from dataclasses import dataclass
from typing import Iterator

LINKTYPE_CAN_SOCKETCAN = 227

CAN_EFF_FLAG = 0x80000000
CAN_RTR_FLAG = 0x40000000

PCAP_MAGIC = 0xA1B2C3D4
PCAP_HEADER = struct.Struct("<IHHiIII")
RECORD_HEADER = struct.Struct("<IIII")
CAN_FRAME = struct.Struct("<IBBBB8s")  # can_id, dlc, pad, res0, len8_dlc, data


@dataclass
class CanRecord:
    can_id: int
    data: bytes
    extended: bool
    rtr: bool
    timestamp: float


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
    ) -> None:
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


class PcapReader:
    """Iterate CAN frames from a pcap file written with LINKTYPE_CAN_SOCKETCAN."""

    def __init__(self, path: str) -> None:
        self._file = open(path, "rb")
        magic = self._file.read(4)
        if magic == b"\xd4\xc3\xb2\xa1":  # written on a little-endian host
            self._endian = "<"
        elif magic == b"\xa1\xb2\xc3\xd4":  # written on a big-endian host
            self._endian = ">"
        elif magic in (b"\x4d\x3c\xb2\xa1", b"\xa1\xb2\x3c\x4d"):
            raise ValueError("nanosecond-resolution pcap is not supported")
        else:
            raise ValueError("not a pcap file (pcapng is not supported)")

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

    def __iter__(self) -> Iterator[CanRecord]:
        while True:
            record = self._file.read(self._record.size)
            if len(record) < self._record.size:
                return
            sec, usec, incl_len, _ = self._record.unpack(record)
            payload = self._file.read(incl_len)
            if len(payload) < incl_len:
                return
            if incl_len < self._can.size:
                continue

            raw_id, dlc, _, _, _, data = self._can.unpack_from(payload)
            extended = bool(raw_id & CAN_EFF_FLAG)
            rtr = bool(raw_id & CAN_RTR_FLAG)
            can_id = raw_id & (0x1FFFFFFF if extended else 0x7FF)
            yield CanRecord(
                can_id=can_id,
                data=data[: min(dlc, 8)],
                extended=extended,
                rtr=rtr,
                timestamp=sec + usec / 1_000_000,
            )

    def close(self) -> None:
        self._file.close()

    def __enter__(self) -> "PcapReader":
        return self

    def __exit__(self, *exc) -> None:
        self.close()
