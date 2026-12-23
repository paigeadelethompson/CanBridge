# Copyright (c) 2026 Ravenhammer Research Inc. All rights reserved.
# Proprietary and confidential - internal tool of Ravenhammer Research Inc.
# Unauthorized use, copying or distribution is prohibited. See LICENSE.

"""Command line entry point for the CAN bridge host tool."""

from __future__ import annotations

import argparse
import os
import sys
import time

import serial
from serial.tools import list_ports

from . import __version__, protocol
from .device import Device, DeviceError
from .pcap import PcapReader, PcapWriter, PcapngWriter


def resolve_port(explicit: str | None) -> str:
    if explicit:
        return explicit
    env = os.environ.get("CANBRIDGE_PORT")
    if env:
        return env

    ports = list(list_ports.comports())

    def score(port) -> int:
        text = " ".join(
            filter(None, [port.manufacturer, port.product, port.description, port.hwid])
        ).lower()
        if "ch343" in text or "1a86" in text:
            return 2
        if "espressif" in text or "303a" in text:
            return 1
        return 0

    ports.sort(key=score, reverse=True)
    if ports and score(ports[0]) > 0:
        return ports[0].device
    if len(ports) == 1:
        return ports[0].device
    available = ", ".join(p.device for p in ports) or "none"
    raise SystemExit(f"cannot determine serial port; use --port (available: {available})")


def open_device(args: argparse.Namespace) -> Device:
    return Device(resolve_port(args.port), baud=args.baud)


def parse_can_frame(text: str) -> protocol.CanFrame:
    if "#" not in text:
        raise argparse.ArgumentTypeError("expected <id>#<data>, e.g. 123#DEADBEEF")
    id_part, data_part = text.split("#", 1)
    try:
        can_id = int(id_part, 16)
    except ValueError:
        raise argparse.ArgumentTypeError(f"invalid CAN id '{id_part}'")

    extended = len(id_part) > 3
    rtr = data_part.upper().startswith("R")
    if rtr:
        data = b""
    else:
        try:
            data = bytes.fromhex(data_part)
        except ValueError:
            raise argparse.ArgumentTypeError(f"invalid CAN data '{data_part}'")
    if len(data) > 8:
        raise argparse.ArgumentTypeError("CAN classic data is at most 8 bytes")
    if extended and can_id > 0x1FFFFFFF:
        raise argparse.ArgumentTypeError("extended CAN id out of range")
    if not extended and can_id > 0x7FF:
        raise argparse.ArgumentTypeError("standard CAN id out of range (use 8 hex digits for extended)")

    return protocol.CanFrame(can_id=can_id, extended=extended, rtr=rtr, data=data)


def cmd_info(args: argparse.Namespace) -> int:
    with open_device(args) as dev:
        print(dev.info().format())
    return 0


def cmd_mac(args: argparse.Namespace) -> int:
    with open_device(args) as dev:
        mac = dev.mac()
        if not mac:
            print("error: device did not report a MAC address", file=sys.stderr)
            return 1
        print(mac)
    return 0


def cmd_set(args: argparse.Namespace) -> int:
    with open_device(args) as dev:
        if args.key == "group":
            group = int(args.value, 0)
            if not 0 <= group <= 255:
                raise SystemExit("group must be 0..255")
            dev.set_group(group)
        elif args.key == "bitrate":
            bitrate = 0 if args.value == "auto" else int(args.value, 0) * 1000
            if bitrate < 0:
                raise SystemExit("bitrate must be a positive number of kbit/s, or 'auto'")
            dev.set_bitrate(bitrate)
            if bitrate:
                print(f"CAN bitrate set to {bitrate // 1000} kbit/s")
            else:
                print("CAN bitrate set to auto")
        elif args.key in ("group-a", "group-b"):
            group = int(args.value, 0)
            if not 0 <= group <= 255:
                raise SystemExit("group must be 0..255")
            dev.set_group_bus(0 if args.key == "group-a" else 1, group)
        elif args.key in ("bitrate-a", "bitrate-b"):
            bitrate = 0 if args.value == "auto" else int(args.value, 0) * 1000
            if bitrate < 0:
                raise SystemExit("bitrate must be a positive number of kbit/s, or 'auto'")
            dev.set_bitrate_bus(0 if args.key == "bitrate-a" else 1, bitrate)
        elif args.key == "gateway":
            if args.value not in ("on", "off", "1", "0"):
                raise SystemExit("gateway must be on or off")
            dev.set_gateway(args.value in ("on", "1"))
        elif args.key in ("bus-a", "bus-b"):
            if args.value not in ("on", "off", "1", "0"):
                raise SystemExit("bus enable must be on or off")
            dev.set_bus_enabled(0 if args.key == "bus-a" else 1,
                                args.value in ("on", "1"))
        elif args.key == "channel":
            channel = int(args.value, 0)
            if not 1 <= channel <= 13:
                raise SystemExit("channel must be 1..13")
            dev.set_channel(channel)
        print(f"{args.key} updated")
    return 0


def cmd_dump(args: argparse.Namespace) -> int:
    fmt = args.format
    path = args.output
    if path is None and not args.no_pcap:
        path = time.strftime(f"canbridge-%Y%m%d-%H%M%S.{fmt}")

    writer = None
    if not args.no_pcap:
        writer = PcapngWriter(path) if fmt == "pcapng" else PcapWriter(path)

    saved = 0
    bus_mask = {"a": 0x1, "b": 0x2, "both": 0x3}[args.bus]
    with open_device(args) as dev:
        dev.set_dump(True, bus_mask | (0x4 if args.all else 0))
        if path:
            print(f"dumping to {path} (Ctrl-C to stop)", file=sys.stderr)
        try:
            while True:
                for frame in dev.can_frames(0.5):
                    if writer and (args.all or frame.direction == protocol.CAN_DIR_LOCAL):
                        writer.write(
                            frame.can_id,
                            frame.data,
                            extended=frame.extended,
                            rtr=frame.rtr,
                            origin=frame.origin,
                            bus=frame.bus,
                        )
                        saved += 1
                    if args.display:
                        print(frame, flush=True)
        except KeyboardInterrupt:
            pass
        finally:
            try:
                dev.set_dump(False)
            except Exception:
                pass
            if writer:
                writer.close()
    if path:
        print(f"saved {saved} frames to {path}", file=sys.stderr)
    return 0


def cmd_inject(args: argparse.Namespace) -> int:
    frames = list(args.frames)
    if args.file:
        with PcapReader(args.file) as reader:
            for record in reader:
                frames.append(
                    protocol.CanFrame(
                        can_id=record.can_id,
                        extended=record.extended,
                        rtr=record.rtr,
                        data=record.data,
                    )
                )
    if not frames:
        raise SystemExit("nothing to inject: give frames or --file")

    dest = {"a": protocol.DEST_BUS_A, "b": protocol.DEST_BUS_B,
            "both": protocol.DEST_BUS_A | protocol.DEST_BUS_B}[args.bus]
    if args.scope == "all":
        dest |= protocol.DEST_RADIO
    with open_device(args) as dev:
        for index, frame in enumerate(frames, 1):
            dev.inject_dest(frame, dest)
            if not args.quiet:
                print(f"sent {frame}")
            elif index % 100 == 0:
                print(f"{index}/{len(frames)} injected...", file=sys.stderr)
    if args.quiet:
        print(f"injected {len(frames)} frames")
    return 0


def cmd_shell(args: argparse.Namespace) -> int:
    try:
        from IPython import start_ipython
    except ImportError:
        raise SystemExit("ipython is not installed - run 'poetry install' in cli/")

    def save_can(path: str, packets, format: str = "pcap") -> None:
        """Write scapy CAN packets or (id, data) tuples to a capture file."""
        writer_cls = PcapngWriter if format == "pcapng" else PcapWriter
        with writer_cls(path) as writer:
            for pkt in packets:
                if hasattr(pkt, "identifier"):
                    flags = int(getattr(pkt, "flags", 0) or 0)
                    writer.write(
                        int(pkt.identifier),
                        bytes(pkt.data),
                        extended=bool(flags & 0x4),
                        rtr=bool(flags & 0x2),
                    )
                else:
                    can_id, data = pkt[0], pkt[1]
                    writer.write(int(can_id), bytes(data), extended=int(can_id) > 0x7FF)

    namespace: dict = {
        "protocol": protocol,
        "PcapWriter": PcapWriter,
        "PcapngWriter": PcapngWriter,
        "PcapReader": PcapReader,
        "save_can": save_can,
    }

    try:
        from scapy.all import Packet, Raw, rdpcap, wrpcap

        namespace.update({"Packet": Packet, "Raw": Raw, "rdpcap": rdpcap, "wrpcap": wrpcap})
        try:
            from scapy.layers.can import CAN, CANFD

            namespace.update({"CAN": CAN, "CANFD": CANFD})
        except ImportError:
            from scapy.contrib.can import CAN  # type: ignore

            namespace["CAN"] = CAN
    except ImportError:
        print("warning: scapy is not installed - shell without scapy helpers", file=sys.stderr)

    print(
        "CAN bridge shell - preloaded: CAN/CANFD, Packet, Raw, rdpcap, wrpcap, "
        "PcapWriter, PcapngWriter, PcapReader, save_can, protocol\n"
        "example: pkts = [CAN(identifier=0x123, data=b'\\xde\\xad')]; save_can('out.pcapng', pkts, format='pcapng')"
    )
    start_ipython(argv=args.ipython_args, user_ns=namespace)
    return 0


def cmd_stats(args: argparse.Namespace) -> int:
    with open_device(args) as dev:
        text = dev.info().format()
    for line in text.splitlines():
        if line.startswith(("stats=", "can_state=", "buses=", "busA", "busB")):
            print(line)
    return 0


def cmd_reboot(args: argparse.Namespace) -> int:
    with open_device(args) as dev:
        dev.reboot()
    print("device rebooting")
    return 0


def main(argv: list[str] | None = None) -> int:
    parser = argparse.ArgumentParser(
        prog="canbridge",
        description="Host CLI for the CanBridge CAN bridge/gateway firmware",
    )
    parser.add_argument("-p", "--port", help="serial port (default: $CANBRIDGE_PORT or autodetect)")
    parser.add_argument("--baud", type=int, default=115200, help="serial baud rate (default 115200)")
    parser.add_argument("--version", action="version", version=__version__)

    sub = parser.add_subparsers(dest="command", required=True)

    sub.add_parser("info", help="show device configuration, peers and counters").set_defaults(
        func=cmd_info
    )
    sub.add_parser("mac", help="print the device MAC address").set_defaults(func=cmd_mac)

    p_set = sub.add_parser("set", help="change a setting")
    p_set.add_argument("key", choices=["group", "bitrate", "channel", "group-a", "group-b",
                                       "bitrate-a", "bitrate-b", "gateway",
                                       "bus-a", "bus-b"])
    p_set.add_argument("value", help="group 0..255, bitrate kbit/s or 'auto', channel 1..13")
    p_set.set_defaults(func=cmd_set)

    p_dump = sub.add_parser("dump", help="stream CAN frames to a capture file")
    p_dump.add_argument(
        "-o", "--output", help="capture file (default: canbridge-<timestamp>.<format>)"
    )
    p_dump.add_argument(
        "--format",
        choices=["pcap", "pcapng"],
        default="pcapng",
        help="capture format (default: pcapng; pcapng records the source node per frame)",
    )
    p_dump.add_argument("--display", action="store_true", help="print frames as they arrive")
    p_dump.add_argument("--all", action="store_true", help="also record frames bridged from other buses")
    p_dump.add_argument("--no-pcap", action="store_true", help="do not write a capture file")
    p_dump.add_argument("--bus", choices=["a", "b", "both"], default="both",
                        help="which local bus to dump (default both)")
    p_dump.set_defaults(func=cmd_dump)

    p_inject = sub.add_parser("inject", help="send CAN frames on the local bus (candump syntax)")
    p_inject.add_argument(
        "frames", nargs="*", type=parse_can_frame, metavar="ID#DATA", help="e.g. 123#DEADBEEF"
    )
    p_inject.add_argument("-f", "--file", help="inject frames read from a pcap file")
    p_inject.add_argument("-q", "--quiet", action="store_true", help="only print a summary")
    p_inject.add_argument("--bus", choices=["a", "b", "both"], default="a",
                          help="destination bus (default a)")
    p_inject.add_argument(
        "--scope",
        choices=["local", "all"],
        default="local",
        help="local: only this CAN bus (default); all: also forward to every bridge node",
    )
    p_inject.set_defaults(func=cmd_inject)

    p_shell = sub.add_parser(
        "shell", help="IPython shell with scapy preloaded for crafting CAN packets"
    )
    p_shell.set_defaults(func=cmd_shell, ipython_args=[])

    sub.add_parser("stats", help="show bridge counters").set_defaults(func=cmd_stats)
    sub.add_parser("reboot", help="restart the device").set_defaults(func=cmd_reboot)

    args, extra = parser.parse_known_args(argv)
    if extra:
        if args.command == "shell":
            args.ipython_args = extra
        else:
            parser.error(f"unrecognized arguments: {' '.join(extra)}")
    try:
        return args.func(args)
    except (DeviceError, serial.SerialException, OSError) as exc:
        print(f"error: {exc}", file=sys.stderr)
        return 1


if __name__ == "__main__":
    sys.exit(main())
