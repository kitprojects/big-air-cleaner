# Big Air Cleaner - ESP32-S2 Fan Controller

Custom firmware for the Vevor 12" shutter fan, adding WiFi control, MQTT/Home Assistant integration, and OTA updates.

## Hardware

- **MCU:** Lolin S2 Mini (ESP32-S2)
- **Fan:** Vevor 12" shutter fan with TRRS connector (10V, GND, PWM)
- **GPIO 8:** PWM output to fan controller (via FET level shifter)
- **GPIO 4:** ADC input to read original controller's PWM (via 16k/24k resistor divider + 1µF RC filter)

### Wiring Notes

The fan uses a TRRS (3.5mm audio-style) connector, which means the 10V supply is current-limited for short-circuit protection. This limits the available power for the ESP32.

**IMPORTANT:** When tapping power from the fan's DC-DC converter, connect to the OUTPUT side of the inductor, not the SW (switch) node. The SW node has the raw switching waveform and will cause major noise issues. An inductor looks like a short at DC when testing with a multimeter, so continuity testing can be misleading.

## Features

- **Web dashboard** with speed slider, MQTT config, and OTA updates
- **MQTT integration** with Home Assistant auto-discovery (fan entity + auto/manual mode switch)
- **Local control detection** - reads the original controller's PWM via ADC, enters local mode when physical buttons are used
- **Auto/Manual mode** - manual mode ignores remote commands entirely
- **OTA updates** via web dashboard
- **Factory reset** - toggle between speed 0 and 1 five times within 10 seconds

## Power Optimization

The firmware is configured for low power consumption to avoid overloading the fan's marginal power supply:

- CPU frequency: 80MHz (vs default 240MHz)
- WiFi TX power: 8dBm (vs default 20dBm)
- Brownout detection: disabled

## ADC Signal Processing

The ADC reads the original controller's PWM signal (filtered to DC by an RC circuit). To handle noise:

1. **16x oversampling** - each reading is the average of 16 samples
2. **EMA filter** - exponential moving average with alpha ≈ 0.19 smooths out noise
3. **15% change threshold** - small fluctuations don't trigger local mode
4. **Remote command cooldown** - 3 seconds after a web/MQTT command, ADC changes are ignored

### Calibration

The fan has 10 discrete speed settings. Calibration bins are hardcoded:
```
28, 929, 1188, 1525, 1751, 2013, 2267, 2524, 2820, 3100 mV
```

Hidden calibration UI available at `http://<device-ip>/?cal=1`

## ESP32-S2 ADC Quirks

**The ESP32-S2 ADC is 13-bit (0-8191), not 12-bit!** This is documented in the v4.3 IDF docs but easy to miss. The `ADC_BITWIDTH_12` setting doesn't work as expected. Scale raw values with 8191, not 4095.

## Building

Requires ESP-IDF v5.x.

```bash
cd big-air-cleaner
idf.py set-target esp32s2
idf.py build
```

### Flashing (ESP32-S2 native USB)

1. Hold BOOT while plugging in USB (enters download mode)
2. `cd build && esptool.py --chip esp32s2 -p /dev/cu.usbmodem01 --before=no_reset --after=no_reset write_flash @flash_args`
3. Unplug and replug (without holding BOOT) to boot normally

## Configuration

On first boot, the device creates a WiFi AP named `ESP-XXXXXX`. Connect and configure via the captive portal.

### MQTT

Configure MQTT broker via the web dashboard. The device publishes Home Assistant discovery messages every 60 seconds.

## Files

- `main/fan_control.c` - PWM output, ADC input, calibration, mode management
- `main/mqtt.c` - MQTT client with Home Assistant discovery
- `main/web_server.c` - HTTP server with dashboard and API endpoints
- `main/ota.c` - OTA update handling
- `main/web/dashboard.html` - Control UI

## License

MIT
