# Copyright (c) 2026 Ravenhammer Research Inc. All rights reserved.
#
# Proprietary and confidential - internal tool of Ravenhammer Research Inc.
# Unauthorized use, copying or distribution is prohibited. See LICENSE.

"""Host tests: run with `python3 -m pytest cli/tests` or unittest discover."""

import os
import struct
import sys
import tempfile
import unittest

sys.path.insert(0, os.path.join(os.path.dirname(__file__), ".."))

from canbridge import protocol
from canbridge.pcap import PcapReader, PcapngWriter


def can_event(direction, origin, frame_bytes, bus=None):
    payload = bytes([direction]) + struct.pack("<I", 1234) + origin + frame_bytes
    if bus is not None:
        payload += bytes([bus])
    return payload


class TestProtocol(unittest.TestCase):
    def test_decode_can_new_bus_byte(self):
        frame = protocol.encode_can(0x123, b"\xde\xad")
        decoded = protocol.decode_can(
            can_event(protocol.CAN_DIR_LOCAL, b"\x00" * 6, frame, bus=1)
        )
        self.assertEqual(decoded.bus, 1)
        self.assertEqual(decoded.can_id, 0x123)
        self.assertEqual(decoded.data, b"\xde\xad")

    def test_decode_can_old_no_bus_byte(self):
        frame = protocol.encode_can(0x123, b"\x01")
        local = protocol.decode_can(
            can_event(protocol.CAN_DIR_LOCAL, b"\x00" * 6, frame)
        )
        self.assertEqual(local.bus, 0)
        radio = protocol.decode_can(
            can_event(protocol.CAN_DIR_RADIO, b"\x24\x6f\x28\xaa\xbb\xcc", frame)
        )
        self.assertEqual(radio.bus, protocol.BUS_RADIO)

    def test_info_buses(self):
        info = protocol.DeviceInfo()
        payload = bytes([protocol.INFO_BUSES, 2, 1])
        for group, bitrate in ((1, 500000), (2, 250000)):
            payload += bytes([group]) + struct.pack("<I", bitrate)
            payload += bytes([1, 1]) + struct.pack(
                "<8I", 0, 0, 3, 10, 9, 1, 4, 5
            )
        payload += struct.pack("<I", 7)
        self.assertTrue(info.apply(payload))
        self.assertEqual(info.bus_count, 2)
        self.assertTrue(info.gateway)
        self.assertEqual(info.buses[1]["group"], 2)
        self.assertEqual(info.buses[1]["bitrate"], 250000)
        self.assertEqual(info.buses[0]["gateway_fwd"], 4)
        self.assertEqual(info.suppressed, 7)
        self.assertIn("busB", info.format())

    def test_info_legacy_still_parses(self):
        info = protocol.DeviceInfo()
        config = bytes([protocol.INFO_CONFIG, 1]) + struct.pack("<I", 500000)
        config += bytes([1]) + b"\x24\x6f\x28\xaa\xbb\xcc"
        self.assertTrue(info.apply(config))
        stats = bytes([protocol.INFO_STATS]) + struct.pack("<9I", *range(9))
        stats += bytes([1]) + struct.pack("<3I", 0, 0, 0)
        self.assertTrue(info.apply(stats))
        self.assertEqual(info.stats["local_rx"], 0)


class TestPcapngBusIdentity(unittest.TestCase):
    def test_bus_interfaces_round_trip(self):
        with tempfile.TemporaryDirectory() as tmp:
            path = os.path.join(tmp, "out.pcapng")
            mac = b"\x24\x6f\x28\xaa\xbb\xcc"
            with PcapngWriter(path) as writer:
                writer.write(0x100, b"\x01", origin=b"", bus=0)
                writer.write(0x101, b"\x02", origin=b"", bus=1)
                writer.write(0x102, b"\x03", origin=mac, bus=1)
            with PcapReader(path) as reader:
                records = list(reader)
            self.assertEqual([r.can_id for r in records], [0x100, 0x101, 0x102])
            self.assertEqual([r.bus for r in records], [0, 1, 1])
            self.assertEqual(records[2].origin, mac)


if __name__ == "__main__":
    unittest.main()
