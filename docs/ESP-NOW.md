# ESP-NOW notes

Reference notes for the radio link used to couple the bridge nodes.

## What ESP-NOW is

ESP-NOW is Espressif's connectionless, peer-to-peer protocol built on top of
Wi-Fi. Data is carried in **vendor-specific action frames** - Wi-Fi management
frames that are sent without any association, authentication or IP layer. There
is no router, no SSID, no DHCP, no TCP/IP stack involved.

Properties:

- **Fast setup**: no handshake; a peer can send as soon as the peer entry
  exists (typically a few ms end-to-end, often quoted as < 5 ms).
- **Short payloads**: 250 bytes max per frame (ESP-NOW v1). ESP-NOW v2 on newer
  chips (including the ESP32-S3) allows up to 1470 bytes with encryption.
- **Unicast or broadcast**: unicast frames are acknowledged at the link layer
  and retried; broadcast (`FF:FF:FF:FF:FF:FF`) is fire-and-forget, one
  transmission reaching everyone on the channel.
- **Channel-bound**: all participants must be on the same Wi-Fi channel. A
  peer entry can pin a channel, or channel 0 means "whatever the interface
  uses".
- **Optional encryption**: per-peer keys (LMK/PMK in v1). Off by default.
- Works alongside normal Wi-Fi on the same interface (ESP-NOW in STA or AP
  mode, no connection required).

The Wi-Fi interface still has to be initialized and started (`esp_wifi_init`,
`esp_wifi_set_mode(WIFI_MODE_STA)`, `esp_wifi_start`) before `esp_now_init()`.

## API essentials (ESP-IDF)

```c
esp_now_init();
esp_now_register_send_cb(send_cb);    // (esp_now_send_info_t *, esp_now_send_status_t)
esp_now_register_recv_cb(recv_cb);    // (esp_now_recv_info_t *, const uint8_t *, int)

esp_now_peer_info_t peer = {
    .peer_addr = {0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF},  // broadcast
    .channel = 0,                                       // current channel
    .ifidx = WIFI_IF_STA,
    .encrypt = false,
};
esp_now_add_peer(&peer);
esp_now_send(peer.peer_addr, data, len);
```

Broadcast also needs a peer entry for the broadcast address. Unicast requires
one peer entry per destination MAC.

## Latency and throughput

- Latency is dominated by airtime and the Wi-Fi driver, typically 1-5 ms.
- Throughput is shared-medium limited, not a link rate: expect on the order of
  100 kbit/s - 1 Mbit/s of usable payload between nearby nodes, depending on
  channel congestion, payload size and retries.
- Power save hurts latency badly - disable it (`esp_wifi_set_ps(WIFI_PS_NONE)`)
  for a bridge.
- Every ESP-NOW frame is a plain 802.11 frame, so it can collide with other
  Wi-Fi traffic on the channel; the driver retries unicast but broadcast has
  no retry.

## How this project uses it

The link layer (`src/link.c`) carries CAN frames between bridge nodes:

```
magic "CBRG" (4) | version (1) | type (1) | group (1) | count (1) | seq (u16) | origin MAC (6)
[ | CAN entries: id (u32) | flags (1) | dlc (1) | data[8] ]  x count
```

- **Stateless broadcast**: every frame packet is sent to `FF:FF:FF:FF:FF:FF`.
  There are no beacons, no peer table and no pairing - a node keeps no state
  about the other nodes at all.
- **Frame packets** batch up to 16 CAN frames (16 + 16×14 = 240 bytes, under
  the 250-byte v1 limit). The batching window is 1 ms, so a busy bus does not
  turn into one radio frame per CAN frame.
- **Group filtering**: only nodes with the same `group` value accept each
  other's packets, so independent bridge clusters can coexist in range.
- **No loops**: a node only sends *local CAN → radio* and *radio → local CAN*.
  Radio traffic is never re-broadcast, no matter how many nodes are present.
- **Duplicate suppression**: `(origin, seq)` is exact; a short content-hash
  window catches the same CAN frame arriving twice (e.g. two nodes on one bus).
- **Fixed channel**: all nodes must use the same Wi-Fi channel (default 1,
  settable with `canbridge set channel`). There is no scanning.

## Security

ESP-NOW here is unencrypted broadcast: anyone in radio range who knows or
guesses the group byte can inject frames. ESP-NOW's link-layer encryption only
works on unicast peers, which this stateless design deliberately avoids. The
`group` field is a filter, not authentication.

References: <https://docs.espressif.com/projects/esp-idf/en/stable/esp32s3/api-reference/network/esp_now.html>,
<https://www.espressif.com/sites/default/files/documentation/esp-now_user_guide_en.pdf>

## CanBridge link protocol v2

Header: `CBRG | version=2 | type | group | count | seq u16 | origin MAC |
src_bus | flags`, then `count` 14-byte classic CAN entries (id, flags, dlc,
data[8]), batched up to 16. `src_bus` is the origin node's bus (0/1) and is
identity only - routing is by `group` alone, and a receiving dual node
delivers to its local buses in that group, never across the gateway into
the other group. v2 is a flag day: v1 nodes ignore v2 packets and vice
versa, so reflash every node. ESP-NOW stays on 2.4 GHz channels 1..13 on
all targets including the dual-band C5, so mixed S3/C6/C5 groups work.
