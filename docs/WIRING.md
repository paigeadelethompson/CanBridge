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
channel) form one logical bus. There is no device count and no pairing - nodes
simply broadcast and filter by group.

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

## Termination

![Termination](img/termination.svg)
