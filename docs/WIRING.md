# Wiring

How to connect the ESP32-S3-DEV-KIT-NXRX to CAN transceivers. The firmware
always uses these pins:

| ESP32-S3 | Function |
|---|---|
| `GPIO4` | CAN TX (TWAI) → transceiver TXD/CTX |
| `GPIO5` | CAN RX (TWAI) ← transceiver RXD/CRX |

The diagrams are hand-written SVG in `img/`, so they stay readable in any
viewer and can be diffed as text.

## Bridge topology

![Bridge topology](img/bridge-topology.svg)

One device per CAN bus. All devices in the same `group` (and on the same Wi-Fi
channel) form one logical bus. There is no fixed device count - peers are
discovered by beacons and expire after 5 s.

## WCMCU-230 (SN65HVD230, 3.3 V)

![WCMCU-230 wiring](img/wiring-wcmcu230.svg)

| ESP32-S3 | WCMCU-230 | Note |
|---|---|---|
| `GPIO4` | `CTX / TXD` | CAN TX |
| `GPIO5` | `CRX / RXD` | CAN RX |
| `3V3` | `VCC` | 3.3 V - do not use 5 V |
| `GND` | `GND` | common ground |
| - | `CAN_H` / `CAN_L` | to the CAN bus |

This is the simplest option: no level shifting. Check the markings on your
module - if it is the SN65HVD230 variant this table applies directly.

## HW-184 (MCP2515 + TJA1050, 5 V)

![HW-184 wiring](img/wiring-hw184.svg)

The HW-184 is a 5 V board (`VCC` = 5 V, from the dev kit's `5V` pin).

**Panel A - use the TJA1050 as the transceiver (works with this firmware):**

| ESP32-S3 | HW-184 | Note |
|---|---|---|
| `GPIO4` | TJA1050 `TXD` (pin 1) | 3.3 V logic; add a 74HCT125 if unreliable |
| `GPIO5` | TJA1050 `RXD` (pin 4) via 10k/20k divider | RXD is a 5 V output |
| `5V` | `VCC` | 5 V |
| `GND` | `GND` | common ground |
| - | TJA1050 `S` (pin 8) → GND | high-speed mode |

The MCP2515 also drives TXD/RXD, so it must be removed (or its pins 1 and 4
lifted) before the ESP32 can use the transceiver.

**Panel B - use the MCP2515 over SPI (not supported by this firmware):**

| ESP32-S3 | via 74HCT125 (5 V) | HW-184 |
|---|---|---|
| `SCK` | yes | `SCK` |
| `MOSI` | yes | `SI` |
| `CS` | yes | `CS` |
| `MISO` | via 10k/20k divider | `SO` |
| `GND` | - | `GND` |

This needs an MCP2515 driver, which the bridge firmware does not include.

## Termination

![Termination](img/termination.svg)

- One 120 Ω resistor at each physical end of the bus (two total), never one
  per node.
- Many transceiver modules already have a 120 Ω resistor onboard - check
  before adding another.
- Keep stubs short (a few cm at 500 kbit/s) and share one ground reference.
