# Copyright (c) 2026 Ravenhammer Research Inc. All rights reserved.
# Proprietary and confidential - internal tool of Ravenhammer Research Inc.
# Unauthorized use, copying or distribution is prohibited. See LICENSE.

"""Serial transport and high-level device API."""

from __future__ import annotations

import time
from typing import Iterator, List, Optional, Tuple

import serial

from . import protocol


class DeviceError(RuntimeError):
    pass


class Device:
    def __init__(self, port: str, baud: int = 115200, timeout: float = 0.05) -> None:
        self.ser = serial.Serial(port, baud, timeout=timeout)
        # boot logs may still be in the buffer; the protocol parser resyncs anyway
        self.ser.reset_input_buffer()
        self._parser = protocol.FrameParser()

    def close(self) -> None:
        self.ser.close()

    def __enter__(self) -> "Device":
        return self

    def __exit__(self, *exc) -> None:
        self.close()

    # -- raw protocol -----------------------------------------------------

    def send(self, msg_type: int, payload: bytes = b"") -> None:
        self.ser.write(protocol.build_frame(msg_type, payload))
        self.ser.flush()

    def events(self, timeout: float = 0.5) -> Iterator[Tuple[int, bytes]]:
        deadline = time.monotonic() + timeout
        while time.monotonic() < deadline:
            data = self.ser.read(64)
            if data:
                yield from self._parser.feed(data)

    def request(
        self, msg_type: int, payload: bytes = b"", timeout: float = 1.0
    ) -> Tuple[Optional[int], List[str], List[str]]:
        """Send a command, collect INFO/ERR text until the matching ACK.

        Returns (ack_status, info_texts, error_texts); ack_status is None on timeout.
        """
        self.send(msg_type, payload)
        info: List[str] = []
        errors: List[str] = []
        ack: Optional[int] = None
        for etype, epayload in self.events(timeout):
            if etype == protocol.EVT_ACK and epayload and epayload[0] == msg_type:
                ack = epayload[1] if len(epayload) > 1 else 1
                break
            if etype == protocol.EVT_INFO:
                info.append(epayload.decode("utf-8", "replace"))
            elif etype == protocol.EVT_ERR:
                errors.append(epayload.decode("utf-8", "replace"))
        return ack, info, errors

    def command(self, msg_type: int, payload: bytes = b"") -> Tuple[List[str], List[str]]:
        ack, info, errors = self.request(msg_type, payload)
        if ack is None:
            raise DeviceError("device did not answer (wrong port or firmware not running?)")
        if ack != 0:
            detail = "; ".join(errors) if errors else f"status {ack}"
            raise DeviceError(f"command failed: {detail}")
        return info, errors

    # -- high level -------------------------------------------------------

    def info(self, timeout: float = 0.8) -> str:
        self.send(protocol.CMD_GET_INFO)
        chunks: List[str] = []
        for etype, payload in self.events(timeout):
            if etype == protocol.EVT_INFO:
                chunks.append(payload.decode("utf-8", "replace"))
        return "".join(chunks)

    def mac(self, timeout: float = 0.8) -> Optional[str]:
        for line in self.info(timeout).splitlines():
            if line.startswith("mac="):
                return line.split("=", 1)[1]
        return None

    def set_group(self, group: int) -> None:
        self.command(protocol.CMD_SET_GROUP, bytes([group]))

    def set_bitrate(self, bitrate: int) -> None:
        self.command(protocol.CMD_SET_BITRATE, bitrate.to_bytes(4, "little"))

    def set_channel(self, channel: int) -> None:
        self.command(protocol.CMD_SET_CHANNEL, bytes([channel]))

    def set_dump(self, on: bool) -> None:
        self.command(protocol.CMD_DUMP, bytes([1 if on else 0]))

    def inject(self, frame: protocol.CanFrame) -> None:
        payload = protocol.encode_can(
            frame.can_id, frame.data, extended=frame.extended, rtr=frame.rtr
        )
        self.command(protocol.CMD_INJECT, payload)

    def reset_stats(self) -> None:
        self.command(protocol.CMD_STATS_RESET)

    def reboot(self) -> None:
        self.command(protocol.CMD_REBOOT)

    def can_frames(self, timeout: float = 0.5) -> Iterator[protocol.CanFrame]:
        for etype, payload in self.events(timeout):
            if etype == protocol.EVT_CAN:
                yield protocol.decode_can(payload)
