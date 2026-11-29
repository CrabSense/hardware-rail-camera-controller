# CrabSense rail camera controller

ESP-IDF firmware for the JC-ESP32P4-M3-DEV board that moves the infrared camera on the rail. Three TMC2209 drivers, one shared enable. The controller stores no farm schedule and no user accounts. It only steps the motors.

## Pins

| ESP32-P4 | TMC2209 |
|---|---|
| GPIO1 | Motor 1 STEP, horizontal |
| GPIO2 | Motor 1 DIR |
| GPIO3 | Motor 2 STEP, vertical left |
| GPIO4 | Motor 2 DIR |
| GPIO5 | Motor 3 STEP, vertical right |
| GPIO20 | Motor 3 DIR |
| GPIO32 | EN shared, active low |
| 3V3 | VIO |
| GND | GND |

MS1 and MS2 stay on the driver board. Both low is 8 microsteps. Coil power VM is not taken from the board 3V3 pin.

## Serial commands

115200 baud. One command per line.

```text
1 fwd
1 rev
1 stop
1 hz 800
status
wifi TenMang|matkhau
kiosk http://192.168.10.20:8090
```

`wifi` and `kiosk` are stored on the board. Reset after `wifi`. The password is not in this repository.

With no Wi-Fi saved, the board opens an open network named `RailCam-` plus the last four MAC hex digits, at `192.168.4.1`. `POST /api/provision` takes `{ "ssid", "password", "kioskUrl" }`. `GET /api/info` lists the three motors as `m1`, `m2` and `m3`. After it joins the farm Wi-Fi it posts `/api/controllers/register` to the Kiosk.

Kiosk forwards `POST /api/command` with `{ "command": "fwd", "channel": "1" }`. `command` is `fwd`, `rev`, `stop`, or `hz`. `GET /api/status` returns the three motor states. Every 5 seconds the board posts `/api/telemetry` when a kiosk URL is saved.

Motor numbers are 1, 2 and 3. Speed is steps per second, from 50 to 8000. Default is 1600. A motor starts disabled. Enable goes low only while at least one motor is stepping.

## Build

ESP-IDF 6.3, target esp32p4.

```text
idf.py set-target esp32p4
idf.py build
idf.py -p COMx flash monitor
```
