# UPPÅTVIND Zigbee end device

ESP32-C6 firmware for this purifier's existing GPIO0 open-drain button, GPIO1 LED feedback, and GPIO21/22 AHT20/BMP280 sensors. The original Wi-Fi YAML remains available in the parent directory.

## Operation

- Standard Fan Control cluster 0x0202: off, low, medium, high. Endpoint 1 uses the HVAC thermostat device identifier; there is no dedicated Home Automation fan device identifier. Only the fan cluster is exposed on that endpoint.
- Temperature, humidity, pressure and controller sleep percentage use standard Zigbee attributes. The fan reports measured LED feedback, including changes from the physical button.
- Sleepy Zigbee end device, receiver off while idle, 1-second parent polling. It does not route traffic for other devices.
- GPIO1 is measured by RMT in 60-ms windows every 2 seconds. The CPU and sleep locks are held only during capture and 100-ms button pulses. Commands use feedback, allow 2.5 seconds between presses and stop after eight attempts.
- Zigbee Low Power preserves its state. When enabled, Wi-Fi stops after the maintenance window, provided Zigbee, the feedback sensor and power management are healthy. BLE is not compiled in.
- Wi-Fi Maintenance requests a ten-minute Wi-Fi window over Zigbee. Every reboot also opens a two-minute Wi-Fi window. Lost Zigbee connectivity or hardware initialization failure keeps Wi-Fi enabled for recovery.
- Zigbee keeps retrying the saved network while Wi-Fi is available. A successful rejoin restores normal Zigbee operation and lets low-power mode turn Wi-Fi off when the maintenance window ends.
- A join that the Zigbee stack aborts on a factory-new device is retried without a factory reset (the third in a row resets). Removal from the coordinator still resets. The reset reason and the previous boot's last Zigbee signals are logged every minute. A rejoin after reboot has taken up to about 100 seconds on the tested installation.
- Native encrypted ESPHome API, password-authenticated OTA and the authenticated local web interface remain available during maintenance. The API key and OTA password can be preserved through migration.

## Build and update

From a clone of this repository:

```sh
cd zigbee
python3 -m venv .venv
source .venv/bin/activate
pip install -r requirements.txt
cp secrets.yaml.example secrets.yaml
# Edit secrets.yaml privately, then edit the substitutions in uppatvind-zigbee.yaml.
esphome config uppatvind-zigbee.yaml
esphome compile uppatvind-zigbee.yaml
```

Generate a unique ESPHome API encryption key for a new installation; preserve the existing key and OTA password when migrating a configured device. The example file contains placeholders, not working credentials. Preserve any intentional trailing spaces in an SSID. `secrets.yaml`, build directories and firmware binaries are ignored by Git.

### Configuration

All installation settings stay in YAML; there is no need to edit C++ for these options. The `substitutions` block at the top of `uppatvind-zigbee.yaml` exposes:

| Setting | Default | Purpose |
| --- | --- | --- |
| `device_name`, `device_friendly_name` | Existing UPPÅTVIND names | Device identity / display name |
| `button_gpio`, `feedback_gpio` | `0`, `1` | Active-low open-drain button and LED feedback input; must be different GPIOs |
| `i2c_sda_gpio`, `i2c_scl_gpio` | `GPIO21`, `GPIO22` | Sensor wiring |
| `bmp280_address` | `0x77` | Change to `0x76` if required by the sensor board |
| `sensor_update_interval` | `60s` | Temperature, humidity and pressure sampling |
| `aht20_temperature_offset`, `bmp280_temperature_offset` | `-1.21`, `-1.60` °C | Calibration for the tested installation; recalibrate for yours |
| `humidity_offset`, `pressure_offset` | `0.0` %, `-2.88` hPa | Humidity and local barometer correction |
| `boot_maintenance_seconds` | `120` | Wi-Fi window after boot; 1–86400 seconds |
| `maintenance_seconds` | `600` | Wi-Fi window requested through Zigbee; 1–86400 seconds |
| `feedback_interval_ms` | `2000` | RMT feedback sampling interval; 1000–60000 ms |

The component also accepts `button_pin`, `feedback_pin`, `boot_maintenance_seconds`, `maintenance_seconds` and `feedback_interval_ms` directly in its `uppatvind_control` block. ESPHome validates GPIOs for the selected chip, rejects identical button/feedback pins, and checks timing bounds. The open-drain polarity, 100-ms button pulse, PWM classification bands and capture window remain the tested hardware-specific implementation.

For a one-off build, substitutions can also be overridden on the command line:

```sh
esphome -s maintenance_seconds 900 -s sensor_update_interval 120s compile uppatvind-zigbee.yaml
```

Configuration edits take effect after compiling and uploading. Home Assistant exposes **WiFi Maintenance** and **Zigbee Low Power** as runtime switches. Low power deliberately defaults off on a fresh installation so you can inspect and pair the device; enable it after commissioning. Its state is restored across reboots. Do not treat `Controller Sleep` as watts saved.

### Wireless maintenance / OTA

For a device already using this Zigbee firmware, turn on **WiFi Maintenance** in ZHA, wait for Wi-Fi, then upload from ESPHome:

```sh
esphome upload uppatvind-zigbee.yaml --device YOUR_DEVICE_IP
```

The encrypted ESPHome API and authenticated web UI are available during that window. Keep the native API credentials in Home Assistant if you want that connection to reconnect during maintenance; normal control and sensors use Zigbee when low power is enabled. The original Wi-Fi firmware's BLE provisioning / fallback hotspot instructions do not apply to this build.

Upload only firmware.ota.bin through the existing ESPHome OTA service. Do not upload a factory image through OTA. The supplied partition table exactly matches the installed 4-MB device; do not reuse it on differently partitioned hardware without reading and checking that hardware's table first.

ESPHome is pinned to 2026.10.2, ESP-IDF is 5.5.6, and the local Zigbee component pins Espressif Zigbee SDK 2.0.4. Local changes add the standard Fan Control descriptor. Physical fan feedback is sent as standard ZCL Report Attributes frames through the documented APS interface; frame serialization was cross-checked with zigpy. SDK 2 stores its network in the existing NVS partition; the unused extra factory-partition requirement is removed to preserve the installed layout.

The migration_probe component provides authenticated, read-only flash/status endpoints during maintenance for backup verification. It requires both web authentication and X-Migration-Key. Backups and compiled firmware contain device credentials: keep them private and do not commit them. To omit the probe from a new production build, remove its `migration_probe:` block and remove `migration_probe` from the `external_components` component list; the remaining Zigbee fan and OTA path do not depend on it.

## Calibration and validation

Temperature was recalibrated on 2026-11-10 in normal Zigbee operation against a 24.2 C room reference: AHT20 offset -1.21 C, BMP280 offset -1.60 C. Pressure offset is -2.88 hPa, using a nearby barometer reading 14.568 psi (1004.43 hPa). Calibrate after thermal equilibrium with maintenance Wi-Fi off; Wi-Fi operation temporarily warms the sensors. Sleep percentage measures MCU light-sleep time, not whole-board current. Board LEDs/regulator and purifier motor power require a physical meter to quantify.

The tested installation was migrated wirelessly, with no enclosure disassembly, and verified for off/low/medium/high feedback, maintenance recovery, calibrated sensors and Wi-Fi-off operation. It averaged about 94% MCU light-sleep time over a multi-hour observation; whole-board power was not measured. Device-specific flash backups, reports and credentials are intentionally not published in this repository.

Run the configuration regression checks with the same pinned environment:

```sh
python -m unittest discover -s tests -v
sh tests/run-zigbee-rejoin-test.sh components/zigbee
```

These checks verify generated C++ defaults and overrides, and reject conflicting pins / invalid timings. They do not replace a full compile or hardware acceptance test.

Local Zigbee component files are derived from ESPHome 2026.10.2: https://github.com/esphome/esphome/tree/2026.10.2/esphome/components/zigbee . The upstream [ESPHome license](components/zigbee/LICENSE) is included alongside that copy. Local modifications dated 2026-11-10 add Fan Control descriptors and remove the unused extra factory-partition requirement; see the build notes above. Espressif interfaces: https://github.com/espressif/esp-zigbee-sdk .
