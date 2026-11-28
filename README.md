# Obsv

ESE 1110 Team 06. A PIR motion sensor (ESP32-C6 + HC-SR501) in each group study
room reports to a webserver on this computer, which compares when rooms are
booked with when they are actually used.

| Folder | What |
| --- | --- |
| `webserver/` | Node server (no dependencies, Node 22+): admin page, public page, data in `webserver/data/` |
| `sensor/` | ESP32-C6 firmware |
| `scripts/` | `start.sh` (run the server), `flash.sh` (flash a sensor for a room) |
| `motion_test/` | Bare PIR test: prints `[T] ON/OFF` every second over USB |

## Run the server

```bash
scripts/start.sh
```

- **Admin**, http://localhost:3000, only opens on this computer. Each room shows
  *Raw* (exactly when the PIR output was high), *Occupied* (raw ons less than 5 min
  apart merged into one block; "occupied now" = motion in the last 5 min) and
  *Booked* (click or drag 30-min slots). "Last hour" shows raw pulses live.
- **Public**, `http://<this computer's IP>:3001` (printed at start), is read-only
  and open to anyone on the same network: per room, a row of boxes for BOOKED and
  one for OCCUPIED, one box per 30 min, black = yes. Nobody can edit bookings or
  fake sensor data from it.

## Add a sensor

Plug the board in over USB (close any serial monitor), then:

```bash
scripts/flash.sh 204
```

It prints the board's Wi-Fi MAC address (register it on the university network
first), then bakes the room number, the Wi-Fi name/password (asked once, saved in
`sensor/wifi.env`), this computer's IP and the server's token into the firmware,
flashes it, and waits until the server hears from it. Then put it in the room on
any USB power. To move a sensor to another room, reflash it with the new number.

The sensor sends every change of the PIR output plus a heartbeat every 30 s; a
sensor not heard from for 90 s shows as offline. If this computer's IP changes,
reflash the sensors (or give the computer a fixed IP).

Wiring: PIR VCC -> 5V, OUT -> GPIO 2, GND -> GND. Turn the PIR's time knob (Tx)
fully counterclockwise (~3 s) and keep the jumper on H (repeat trigger), so the
raw signal is close to the actual motion.
