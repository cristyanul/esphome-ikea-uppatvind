# UPPÅTVIND Zigbee end device

ESP32-C6 firmware for this purifier's existing GPIO0 open-drain button, GPIO1 LED feedback, and GPIO21/22 AHT20/BMP280 sensors. The original Wi-Fi YAML remains available in the parent directory.

## Operation

- Standard Fan Control cluster 0x0202: off, low, medium, high. Endpoint 1 uses the HVAC thermostat device identifier; there is no dedicated Home Automation fan device identifier. Only the fan cluster is exposed on that endpoint.
- Temperature, humidity, pressure and controller sleep percentage use standard Zigbee attributes. The fan reports measured LED feedback, including changes from the physical button.
- Sleepy Zigbee end device, receiver off while idle, 1-second parent polling. It does not route traffic for other devices.
- GPIO1 is measured by RMT in 60-ms windows every 2 seconds. The CPU and sleep locks are held only during capture and 100-ms button pulses. Commands use feedback, allow 2.5 seconds between presses and stop after eight attempts.
- Zigbee Low Power preserves its state. When enabled, Wi-Fi stops after the maintenance window, provided Zigbee, the feedback sensor and power management are healthy. BLE is not compiled in.
- Wi-Fi Maintenance requests a ten-minute Wi-Fi window over Zigbee. Every reboot also opens a two-minute Wi-Fi window. Lost Zigbee connectivity or hardware initialization failure keeps Wi-Fi enabled for recovery.
- Native encrypted ESPHome API, password-authenticated OTA and the authenticated local web interface remain available during maintenance. The API key and OTA password can be preserved through migration.

## Build and update

Create a Python virtual environment and install requirements.txt. Copy secrets.yaml.example to secrets.yaml and fill it privately. Preserve any trailing space in the working SSID. Run `esphome compile uppatvind-zigbee.yaml`.

Upload only firmware.ota.bin through the existing ESPHome OTA service. Do not upload a factory image through OTA. The supplied partition table exactly matches the installed 4-MB device; do not reuse it on differently partitioned hardware without reading and checking that hardware's table first.

ESPHome is pinned to 2026.10.2, ESP-IDF is 5.5.6, and the local Zigbee component pins Espressif Zigbee SDK 2.0.4. Local changes add the standard Fan Control descriptor. Physical fan feedback is sent as standard ZCL Report Attributes frames through the documented APS interface; frame serialization was cross-checked with zigpy. SDK 2 stores its network in the existing NVS partition; the unused extra factory-partition requirement is removed to preserve the installed layout.

The migration_probe component provides authenticated, read-only flash/status endpoints during maintenance for backup verification. It requires both web authentication and X-Migration-Key. Backups and compiled firmware contain device credentials: keep them private and do not commit them.

## Calibration and validation

Temperature was recalibrated on 2026-11-10 in normal Zigbee operation against a 24.2 C room reference: AHT20 offset -1.21 C, BMP280 offset -1.60 C. Pressure offset is -2.88 hPa, using a nearby barometer reading 14.568 psi (1004.43 hPa). Calibrate after thermal equilibrium with maintenance Wi-Fi off; Wi-Fi operation temporarily warms the sensors. Sleep percentage measures MCU light-sleep time, not whole-board current. Board LEDs/regulator and purifier motor power require a physical meter to quantify.

The installation report and backup verification in outputs/uppatvind document live acceptance testing. No USB access or enclosure disassembly is needed for the migration performed here.

Local Zigbee component files are derived from ESPHome 2026.10.2: https://github.com/esphome/esphome/tree/2026.10.2/esphome/components/zigbee . Espressif interfaces: https://github.com/espressif/esp-zigbee-sdk .
