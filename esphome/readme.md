# Run ESPHome on HASPone

These examples run ESPHome on the original HASPone D1 mini and PCB. Both use the standard ESPHome `nextion` display component, the original hardware UART wiring, and the on-device `/nextion` page for TFT updates.

| Example | Use it for |
| --- | --- |
| [haspone.yaml](haspone.yaml) | An existing HASPone with Home Assistant MQTT blueprints. It provides stock ESPHome Nextion controls alongside the original MQTT topics and device identity. |
| [esphome-native.yaml](esphome-native.yaml) | An ESPHome project using the HASPone hardware and your own Nextion layout or automations. It uses the ESPHome API and includes a brightness slider. |

## Install an example

1. Save one example in your ESPHome configuration directory. ESPHome 2026.11.2 or newer fetches the required components directly from the [HASPone GitHub repository](https://github.com/HASwitchPlate/HASPone) during the build. All device settings are in the example. [ESPHome external components](https://esphome.io/components/external_components/)
2. Set `device_name` and `friendly_name` at the top. Leave `panel_baud: auto` to detect the serial speed after the plate powers the display. The plate tries the common HASPone rates first, then the other supported rates, and keeps the speed at which the display answers `connect`. Detection leaves the speed stored on the panel alone. If the scan gets no reply, ESPHome boots at 115200 and logs a warning. To skip the scan, set `panel_baud` to the known speed from **LCD Serial Speed** or `nextionBaud` in the original `config.json`. Stock HASPone starts at 115200. Core Functionality's performance option can set it to 921600. [Nextion connection detection](https://nextion.ca/documentation/nextion-upload-protocol-v1-1/)
3. Add the secrets below to your ESPHome `secrets.yaml`. The native example needs the three Wi-Fi and API entries. Add the broker entries for `haspone.yaml`. Use a unique API encryption key for each device. If you have several plates in the same ESPHome install, give each plate's key a unique secret name in its YAML. [ESPHome API encryption](https://esphome.io/components/api/#configuration-variables) · [ESPHome encrypted OTA](https://esphome.io/components/ota/esphome/#encryption)
4. Install from ESPHome Device Builder or run `esphome run haspone.yaml` with the D1 mini connected over USB. Use `esphome-native.yaml` in the command if you chose that example. Save the original flash and settings if you may want to return to the original firmware. Later ESP8266 firmware updates use encrypted ESPHome OTA over Wi-Fi. [ESPHome command line](https://esphome.io/guides/cli/)

```yaml
wifi_ssid: "Your Wi-Fi network"
wifi_password: "Your Wi-Fi password"
haspone_api_key: "Replace with your 32-byte base64 ESPHome key"

# For haspone.yaml
haspone_mqtt_broker: "mqtt.example.lan"
haspone_mqtt_user: "Your MQTT username"
haspone_mqtt_password: "Your MQTT password"
```

The examples follow `main` for their external components. To keep a deployed plate on one version, set `external_components.source.ref` to the tag or commit you tested. [ESPHome Git sources](https://esphome.io/components/external_components/#git)

## Change the panel serial speed

Keep `panel_baud: auto` and use **Nextion Serial Speed** in Home Assistant or the plate's ESPHome web UI. The dropdown shows the active speed. With the panel awake and idle, selecting a rate sends Nextion's persistent `bauds=` command, switches both hardware UARTs, and checks that the panel answers at the new speed. On the next boot ESPHome detects the speed saved on the panel. Remove the example's `select` block if you want to omit the control. [ESPHome template select](https://esphome.io/components/select/template/) · [Nextion instructions](https://nextion.ca/nis/)

## Keep your existing MQTT blueprints

Use `haspone.yaml` with the same physical ESP8266, original MQTT node name, and original broker. The `device_name` substitution supplies the node name and all three availability topics. Set `haspone_mqtt.group`, `haspone_mqtt.discovery_prefix`, `haspone_mqtt.last_page`, and `mqtt.port` to match your old configuration when you used custom values. The compatibility component preserves the original discovery identity based on the MQTT node name and ESP MAC, allowing Home Assistant to reuse the device selected by your blueprints. Keep the shipped HASPone layout or a compatible TFT and keep the Core Functionality automation enabled. [HASPone blueprints](../Home_Assistant/blueprints/README.md)

You can add native ESPHome Nextion entities and automations to either example. Both expose the stock display as `haspone_display`. For example, add a touch sensor for an HMI button configured to send its component ID. Use that button's actual page and component IDs. [ESPHome Nextion display](https://esphome.io/components/display/nextion/) · [Nextion binary sensor](https://esphome.io/components/binary_sensor/nextion/)

```yaml
binary_sensor:
  - platform: nextion
    name: Panel Button
    nextion_id: haspone_display
    page_id: 1
    component_id: 4
```

## Update the Nextion TFT

Open `http://<plate-address>/nextion` on your network. Choose a compiled `.tft` for the panel you have installed. An `.hmi` is an editable project and must be compiled first. [Shipped TFT files](../Nextion_HMI/)

- **Upload a file** sends a TFT directly from your computer through the browser. Keep the page open until the display acknowledges the complete file.
- **Install from a URL** lets the plate fetch a direct HTTP or HTTPS file URL. The server should return HTTP 200 with `Content-Length` for the uncompressed TFT. On ESP8266 the example accepts HTTPS with certificate verification disabled. The legacy MQTT `hasp/<device_name>/command/lcdupdate` command also accepts a TFT URL.

The updater reads the target model from the TFT header and asks the connected display for its model before entering upload mode. It supports `NX3224T024` (Basic), `NX3224F024` (Discovery), and `NX3224K024` (Enhanced). You can set `panel_model` under `haspone_tft` to enforce one of those models in YAML as well.

The updater streams the file in 4096-byte blocks, waits for the panel's acknowledgment for each block, and restarts ESPHome once the panel has time to apply the update. During the transfer it reserves the UART and prevents a simultaneous ESP8266 OTA update. Both update paths were tested on an `NX3224T024_011R` Basic panel at 921600. That panel also passed auto-baud checks at 115200 and 921600. With model detection enabled, the updater rejected an Enhanced TFT before sending any blocks, then installed the matching Basic TFT from a URL. Enhanced and Discovery panels still need hardware verification. [Nextion upload protocol](https://itead.cc/nextion/nextion-hmi-upload-protocol/)

The examples open both device web pages on the local network without a login. To give both pages a login, add the following under `web_server` and define the two secrets. [ESPHome web authentication](https://esphome.io/components/web_server/#configuration-variables)

```yaml
  auth:
    type: digest
    username: !secret haspone_web_user
    password: !secret haspone_web_password
```

## How the hardware is used

| PCB connection | Role |
| --- | --- |
| D4 / GPIO2 | UART1 hardware TX to the Nextion. |
| D7 / GPIO13 | Hardware RX from the Nextion, using swapped UART0 in receive-only mode. |
| D6 / GPIO12 | Powers the Nextion at boot. The updater can cycle it after an interrupted transfer. |
| D1 mini USB | The ESP8266 ROM uses the normal UART0 pins for initial flashing and recovery. |

[`haspone_uart`](components/haspone_uart/) exposes the two directions as one ESPHome UART so stock `nextion` can own the display. Serial logging is disabled and logs are available over the ESPHome API. [`haspone_tft`](components/haspone_tft/) supplies the file and URL update paths on the same hardware UART. [`haspone_mqtt`](components/haspone_mqtt/) is used by the blueprint example and translates the original MQTT commands, replies, and touch events through the stock Nextion component.
