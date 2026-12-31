# myair-esphome

Opinionated ESPHome replacement controller for Advantage Air MyAir5 systems.

The [component](components/myair) talks to the CB10 over RS-485 and exposes each zone to Home Assistant through the ESPHome API. Its [control policy](#control) replaces MyZone, MyAuto and MyTemp. The CB10 still drives the dampers and controls the AC hardware.

## Controllers

Connect the CB10's RS-485 pair to **1 controller at a time**.

| Controller                          | CB10 touchscreen cable                                                   | Updates                     |
| ----------------------------------- | ------------------------------------------------------------------------ | --------------------------- |
| [ESP32](#esp32)                     | Power and data to the A131 base, optional power-only split to the tablet | ESPHome OTA                 |
| [Android tablet](android/README.md) | Full cable to the factory USB puck                                       | Rebuild and install the APK |

## ESP32

The ATOMS3 Lite uses an A131 Atomic RS485 base with automatic transmit enable. Other boards need a hardware UART and a 3.3 V RS-485 transceiver.

<p>
  <img src="docs/images/cb10.jpeg" alt="CB10 touchscreen port" height="320">
  <img src="docs/images/rs485.jpeg" alt="ATOMS3 Lite and A131 wiring" height="320">
</p>

| RJ45 pin | A131 |
| -------- | ---- |
| 1        | A    |
| 2        | B    |
| 4        | GND  |
| 5        | 24 V |

Check for 24 V between pins 5 and 4 before connecting the A131. It powers the Atom.

### Configuration

Add `myair` as an [external component](https://esphome.io/components/external_components/) in your ESPHome device YAML. These UART pins are for the ATOMS3 Lite and A131.

```yaml
external_components:
  - source: github://hydazz/myair-esphome@main
    components: [myair]

uart:
  id: cb_uart
  tx_pin: GPIO6
  rx_pin: GPIO5
  baud_rate: 57600
  rx_buffer_size: 2048

myair:
  uart_id: cb_uart
  zones:
    - zone: 1
      name: Living Room
      sensor_uid: "01186E"
    - zone: 9
      name: Garage
      sensor: false
```

The full [ATOMS3 Lite example](example.yaml) uses the local component for testing changes in this checkout.

## Zones

List the zones to control, including any installer-designated constant zones. Home Assistant device identity follows the output number, so zones can be renamed or reordered.

| Key              | Default  | Meaning                                                     |
| ---------------- | -------- | ----------------------------------------------------------- |
| `zone`           | Required | CB10 output, 1-10                                           |
| `name`           | `Zone n` | Room name                                                   |
| `sensor`         | `true`   | Use `false` for a manual damper with 5% steps               |
| `sensor_uid`     | Optional | Quoted 6-digit hexadecimal [probe ID](#temperature-sensors) |
| `airflow_weight` | `1`      | Relative airflow with the damper fully open                 |

For equal-sized ducts, count independent feeds. Use `2` for 2 feeds or `1` for a single feed split across 2 outlets. The controller applies the installer's damper limits separately.

### Entities

| Zone keys                                   | Created by default | Purpose                                                                    |
| ------------------------------------------- | ------------------ | -------------------------------------------------------------------------- |
| `climate`, `temperature`, `damper`          | With probe         | Room range, measured temperature and damper position                       |
| `cover`                                     | Without probe      | Manual airflow                                                             |
| `min_damper`, `max_damper`                  | No                 | Installer balancing limits in 5% steps                                     |
| `temperature_offset`                        | No                 | Probe calibration from -5 to +5 °C, including the setpoint sent to the box |
| `pair_sensor`, `unpair_sensor`, `sensor_id` | No                 | Pair, remove or identify a probe                                           |

Use `{}` for the default name, a string to rename, or an ESPHome options mapping. Set a key to `false` to omit that entity while keeping the zone under control. The main climate uses `myair.climate`.

```yaml
- zone: 1
  name: Living Room
  temperature_offset: {}
  pair_sensor: {}
  unpair_sensor: {}
  sensor_id: {}
```

## Control

The main climate sets mode and fan speed. Each room has its own Auto range in whole degrees, at least 2 °C apart. Editing the main range updates **all** temperature zones, including rooms that are off. Changing mode preserves the ranges.

| Decision                              | [Control policy](components/myair/controller.cpp)                                                                                                                                                                   |
| ------------------------------------- | ------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------------- |
| First boot                            | AC and configured zones start off. The CB10 keeps balancing limits and constant-zone assignments.                                                                                                                   |
| Auto start                            | Weigh demand by estimated airflow. Start only when an eligible room needs heating or cooling.                                                                                                                       |
| Reference room                        | Start with the room furthest past its target in the chosen direction. Its damper stays at maximum.                                                                                                                  |
| Change reference                      | Once satisfied, hand over to a room more than 0.3 °C past its target. Wait 10 minutes between moves unless the reference is turned off.                                                                             |
| Other rooms                           | The CB10 regulates dampers. Rooms falling behind get up to 1 °C of temporary setpoint adjustment. Saved ranges stay intact.                                                                                         |
| Auto reversal                         | Hold direction for 15 minutes. Demand above 0.5 °C renews the hold. If only the opposite direction is needed, wait with the unit off. If both are needed, reversal requires 1 °C of opposite demand after the hold. |
| Auto fan                              | Step up at most every 10 minutes and down every 20. Drop sooner if too few dampers are open. Manual speeds stay fixed.                                                                                              |
| Airflow                               | Rooms at or below 15% of the largest zone's estimated airflow cannot drive the AC alone. Constant zones cover shortfalls. Keep the old path open until the CB10 confirms its replacement.                           |
| All rooms satisfied                   | Keep regulating with the current reference. If it drops out without another call, stop the unit and keep Auto selected.                                                                                             |
| Only manual zones on                  | Use the AC's own thermostat, saved setpoint and native Auto mode.                                                                                                                                                   |
| Last eligible room or manual zone off | Request AC Off. Leave damper positions and the reference unchanged during fan run-on.                                                                                                                               |

Airflow is estimated from commands. Cooling and reference changes have been tested on the ESP32. Heating, defrost, manual zones and constant zones still need hardware verification.

### Power Feedback

To distinguish an idle compressor from active heating or cooling, add a power sensor in watts and merge `power_feedback` into the existing `myair` block.

```yaml
sensor:
  - platform: homeassistant
    id: ac_power
    entity_id: sensor.ac_power
    internal: true

myair:
  uart_id: cb_uart
  power_feedback:
    sensor: ac_power
    idle_below: 75 W
  # Keep your zones here.
```

Set `idle_below` above standby draw. Power only affects reported activity.

| Feedback                                                | Home Assistant action       |
| ------------------------------------------------------- | --------------------------- |
| CB10 confirms Off                                       | Off                         |
| Below threshold                                         | Idle                        |
| At or above threshold, missing meter or invalid reading | Confirmed AC mode           |
| No new reading                                          | Keep using the last reading |

Room actions also follow damper position. A room at the 5% idle position shows Idle. An open reference room can still show Heating or Cooling after reaching its target.

## Temperature Sensors

<img src="docs/images/temperature-sensor.jpeg" alt="Probe ID marked in red" width="320">

Use the ID marked in red for `sensor_uid`. If the sticker is missing, enable `pair_sensor` and `sensor_id` on the zone.

1. Turn on **Pair Sensor**.
2. Hold the probe button until the LED flashes.
3. Read **Sensor UID** when the CB10 receives the report.

Pairing times out after 60 seconds. Pairing an existing probe moves it to the new zone. **Unpair Sensor** removes it. Saved assignments take precedence over YAML on reconnect.

## Diagnostics

| Entity                          | What to check                                                                                 |
| ------------------------------- | --------------------------------------------------------------------------------------------- |
| Connected                       | Communication with the CB10. Home Assistant can retain old climate values after a disconnect. |
| Reference Zone, AC Mode, AC Fan | What the CB10 reports. The main climate shows the requested mode and fan.                     |
| AC Error                        | Equipment error reported by the CB10                                                          |
| Activity Feedback               | Power, Unavailable or Not configured                                                          |
| Low Battery                     | The box's Check Battery flag can also indicate a missing probe.                               |
| Sensor Report Counter           | Advances on radio reports even when the temperature is unchanged. Wraps after 255.            |
| Sensor Error Flags              | Additive flags of 1 for probe clash, 2 for Check Battery and 4 for motion sensor clash        |
| Unconfirmed Write Batches       | Resyncs that discarded pending writes since startup. The ESPHome log lists those writes.      |

The last 3 diagnostics are disabled by default. The CB10 can repeat a cached temperature for about 10 minutes after a probe loses power.

## Development

```sh
mise install
mise run deps
mise run fmt-check
mise run lint
mise run test
mise run build
```

The host tests cover the protocol and control policy. The root build compiles [tests/firmware.yaml](tests/firmware.yaml). See [Android](android/README.md) for the APK build.

## Acknowledgments

- [cb-daemon](https://github.com/retsimx/cb-daemon) and [aa_interop](https://github.com/gundy/aa_interop) for the protocol work.
- [Tessera for Android](https://github.com/ndom91/homeassistant_espscreen_android/blob/main/docs/ANDROID.md) for the ESPHome host build precedent.
