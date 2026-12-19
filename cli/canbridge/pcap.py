"""Minimal pcap writer for CAN frames (LINKTYPE_CAN_SOCKETCAN, link type 227)."""

from __future__ import annotations

import struct
import time

LINKTYPE_CAN_SOCKETCAN = 227

CAN_EFF_FLAG = 0x80000000
CAN_RTR_FLAG = 0x40000000

PCAP_MAGIC = 0xA1B2C3D4
PCAP_HEADER = struct.Struct("<IHHiIII")
RECORD_HEADER = struct.Struct("<IIII")
CAN_FRAME = struct.Struct("<IBBBB8s")  # can_id, dlc, pad, res0, len8_dlc, data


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
