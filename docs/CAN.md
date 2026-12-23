# CAN bus notes

Reference notes for the CAN side of this project. The bridge firmware uses the
ESP32-S3's TWAI controller; the notes below describe what actually travels on
the wire.

## What CAN is

CAN (Controller Area Network, ISO 11898) is a multi-master, differential,
broadcast serial bus. Every node hears every frame; there are no addresses and
no master. It was designed for short, robust messages (0-8 data bytes in
classic CAN) in noisy environments - automotive, industrial, robotics.

Key properties:

- **Differential signaling** on `CAN_H`/`CAN_L`: the receiver looks at the
  voltage difference, which rejects common-mode noise.
- **Dominant / recessive bits**: logical 0 is *dominant* (driven), logical 1 is
  *recessive*. A single dominant bit overrides any number of recessive ones.
- **Arbitration**: if a node drives a recessive bit while another drives a
  dominant one, it sees the mismatch and backs off. The frame with the
  numerically lowest identifier wins, so low IDs get priority. No data is lost.
- **Broadcast with local filtering**: every frame is seen by every node; each
  node's acceptance filter decides what to keep.
- **Error detection**: CRC, bit stuffing, frame checks, ACK slot and error
  counters make the bus extremely robust.

## Physical layer

- Two wires: `CAN_H` and `CAN_L`, plus a common ground reference.
- **120 Ω termination at each end of the bus** (two terminations total, not
  per node). Many transceiver modules have a 120 Ω resistor already - check
  before adding one. A car's bus is already terminated - when tapping into it,
  do not add another resistor.
- Keep stubs short (a few cm at 500 kbit/s).

Bitrate limits cable length (ISO 11898-2 nominal values):

| Bitrate | Max bus length |
|---|---|
| 1 Mbit/s | 40 m |
| 500 kbit/s | 100 m |
| 250 kbit/s | 250 m |
| 125 kbit/s | 500 m |
| 50 kbit/s | 1000 m |

500 kbit/s is the common automotive default; 125/250 kbit/s are common in
industrial equipment.

## Frame format (classic CAN)

A standard (11-bit ID) data frame:

```
SOF | 11-bit ID | RTR | IDE | r0 | 4-bit DLC | data (0-8 bytes) | 15-bit CRC | CRC delim | ACK slot | ACK delim | EOF(7) | IFS(3)
 1      11        1     1    1      4            0-64 bits         15          1           1          1         7        3
```

- **SOF**: one dominant bit.
- **ID**: 11 bits (standard) or 29 bits (extended frame: 11-bit base + 18-bit
  extension). The Python/CLI tools print standard IDs as 3 hex digits and
  extended IDs as 8.
- **RTR**: dominant for data frames, recessive for *remote* frames (a request
  for data with a given ID and DLC).
- **DLC**: data length code, 0-8. Values 9-15 are legal on the wire but mean 8.
- **CRC + delimiter, ACK slot/delimiter, EOF, IFS**: integrity fields. Any
  receiver that got a good CRC pulls the ACK slot dominant.
- **Bit stuffing**: after five identical bits the transmitter inserts one
  opposite bit; receivers de-stuff. This keeps edges frequent for resync.

Extended frames replace the RTR/IDE area with `SRR | IDE | 18-bit extension |
RTR` before the DLC.

Common bit-timing terms: each bit is divided into time quanta (TQ). The nominal
bit contains `SYNC_SEG + TSEG1 + TSEG2`; the **sample point** is typically
75-80% into the bit. This project uses 20 TQ per bit with an 80% sample point.
All nodes must agree on the bitrate - a wrong bitrate produces error frames and
nothing decodes.

## Errors and bus state

Every node keeps two error counters:

- **TEC** (transmit) and **REC** (receive).
- `TEC <= 127 && REC <= 127`: *error active* - the node sends active error
  frames (6 dominant bits).
- Counters above 127: *error passive* - sends passive error flags (recessive).
- `TEC > 255`: **bus-off** - the node disconnects from the bus. Recovery needs
  128 × 11 recessive bits (or a reset). The firmware's TWAI monitor task
  initiates recovery and restarts the controller automatically.

Error types: bit error, stuff error, CRC error, form error, ACK error.

## Classic CAN vs CAN FD

| | Classic CAN | CAN FD |
|---|---|---|
| Data bytes | 0-8 | 0-64 |
| Data phase bitrate | same as arbitration | can be higher |
| Transceiver | standard | FD-capable required |

The ESP32-S3 TWAI controller is **classic CAN only** (CAN 2.0B) - it cannot do
CAN FD.

## What is TWAI?

**TWAI** stands for **Two-Wire Automotive Interface** - Espressif's name for
the CAN 2.0 controller built into the ESP32-S3 (and other ESP32 chips). It is
not a separate module or chip you buy: it is a peripheral inside the
microcontroller you already have.

- It implements the CAN protocol controller: framing, bit timing, arbitration,
  CRC, error counters, bus-off recovery, acceptance filters and RX/TX queues.
- It only produces/consumes **logic-level** TX/RX signals - it does not drive
  the differential bus itself.
- A **transceiver** is still required (e.g. the SN65HVD230 on the WCMCU-230)
  to turn those logic signals into `CAN_H`/`CAN_L`.

So with the WCMCU-230 you already have everything: TWAI inside the ESP32-S3
plus a transceiver module outside it.

## On the ESP32-S3

- The S3 has the **TWAI** controller built in - it produces/consumes logic-level
  signals, not bus levels.
- A **transceiver** is required (SN65HVD230, TJA1050, MCP2551...) to drive
  `CAN_H`/`CAN_L`. This board has none; see the README for the WCMCU-230
  wiring.
- Wiring in this project: `GPIO4` = CAN TX → transceiver TXD/CTX,
  `GPIO5` = CAN RX ← transceiver RXD/CRX.
- ESP-IDF driver: `driver/twai.h` (`twai_driver_install`, `twai_receive`,
  `twai_transmit`, `twai_get_status_info`, `twai_initiate_recovery`).

## Capturing CAN traffic

Linux SocketCAN exposes CAN frames as 16-byte `struct can_frame` records:

```
can_id (u32) | can_dlc (u8) | pad (u8) | res0 (u8) | len8_dlc (u8) | data[8]
```

`can_id` carries flags in its top bits: `0x80000000` extended ID,
`0x40000000` remote frame, `0x20000000` error frame. This is exactly the payload
used by pcap link type **227** (`LINKTYPE_CAN_SOCKETCAN`), which is what
`canbridge dump` writes (pcapng by default, classic pcap with
`--format pcap`). Wireshark, `candump`-based tooling and `canplot` can read it.

The pcapng writer also records which bridge node a frame came from: one capture
interface per node (named by MAC) plus a per-packet comment `src=<mac>` (or
`src=local`). Classic pcap has no metadata fields for this.

References: <https://en.wikipedia.org/wiki/CAN_bus>,
<https://www.can-cia.org/>, <https://docs.espressif.com/projects/esp-idf/en/stable/esp32s3/api-reference/peripherals/twai.html>,
<https://wiki.linuxfoundation.org/networking/socketcan>

## Two controllers: gateway behaviour

ESP32-C6 has two classic TWAI controllers; ESP32-C5 has two CAN-FD-capable
TWAI controllers (run here in classic mode). A dual node gateways frames
between its two buses and bridges each bus to its own ESP-NOW group. Each
bus keeps its own bitrate (auto-detect per bus), bus-off recovery, and
egress queue. A faster bus feeding a slower bus saturates the slow side:
egress queues drop the oldest frame and count it (`bus_drop` in
`canbridge info`) rather than queueing stale traffic. FIFO transmit order
is kept; CAN arbitration priority is not re-imposed in software.
