# Run ESPHome on HASPone

These examples run ESPHome on the original HASPone hardware. Both use the standard ESPHome `nextion` display component, the original hardware UART wiring, and the on-device `/nextion` page for TFT updates.  This can be deployed to keep full compatibility with the existing blueprints or just start over as a new esphome project to use with your own Nextion project.

| Example | Use it for |
| --- | --- |
| [haspone.yaml](haspone.yaml) | An existing HASPone with Home Assistant MQTT blueprints. It provides stock ESPHome Nextion controls alongside the original MQTT topics and device identity. |
| [esphome-native.yaml](esphome-native.yaml) | An ESPHome project using the HASPone hardware and your own Nextion layout or automations. It uses the ESPHome API and includes a brightness slider. |

## Install an example

1. Save one example in your ESPHome configuration directory.
2. Set `device_name` and `friendly_name` at the top.
3. Add the secrets below to your ESPHome `secrets.yaml`. The native example needs the three Wi-Fi and API entries. Add the broker entries for backward compatibility with existing blueprints and MQTT control.
4. Build and install as normal from ESPHome Device Builder

```yaml
wifi_ssid: "Your Wi-Fi network"
wifi_password: "Your Wi-Fi password"
haspone_api_key: "Replace with your 32-byte base64 ESPHome key"

# For haspone.yaml
haspone_mqtt_broker: "mqtt.example.lan"
haspone_mqtt_user: "Your MQTT username"
haspone_mqtt_password: "Your MQTT password"
```


### ESPHome Components

| Component name | Function |
| --- | --- |
| [`haspone_uart`](components/haspone_uart/) | Exposes split hardware UARTS as one ESPHome UART so stock `nextion` can own the display. Serial logging is disabled and logs are available over the ESPHome API. |
| [`haspone_tft`](components/haspone_tft/) | Handles Nextion file and URL updates, panel power, and other HASPone-specific functions |
| [`haspone_mqtt`](components/haspone_mqtt/) | HASPOne blueprint compatibility layer, translates the original MQTT commands, replies, and touch events through the stock Nextion component. |

## Change the panel serial speed

Keep `panel_baud: auto` and use **Nextion Serial Speed** in Home Assistant or the plate's ESPHome web UI. The dropdown shows the active speed. With the panel awake and idle, selecting a rate sends Nextion's persistent `bauds=` command, switches both hardware UARTs, and checks that the panel answers at the new speed. On the next boot ESPHome detects the speed saved on the panel. Remove the example's `select` block if you want to omit the control.

## Keep your existing MQTT blueprints

Use `haspone.yaml` with the same physical ESP8266, original MQTT node name, and original broker. The `device_name` substitution supplies the node name and all three availability topics. Set `haspone_mqtt.group`, `haspone_mqtt.discovery_prefix`, `haspone_mqtt.last_page`, and `mqtt.port` to match your old configuration if you used custom values. The compatibility component preserves the original discovery identity based on the MQTT node name and ESP MAC, allowing Home Assistant to reuse the device selected by your blueprints. Keep the shipped HASPone layout or a compatible TFT and keep the Core Functionality automation enabled.

You can add native ESPHome Nextion entities and automations to either example. Both expose the stock display as `haspone_display`. For example, add a touch sensor for an HMI button configured to send its component ID. 

```yaml
binary_sensor:
  - platform: nextion
    name: Panel Button
    nextion_id: haspone_display
    page_id: 1
    component_id: 4
```

## Update the Nextion TFT

Open `http://<plate-address>/nextion` on your network. Choose a compiled `.tft` for the panel you have installed.

- **Upload a file** sends a TFT directly from your computer through the browser. Keep the page open until the display acknowledges the complete file.
- **Install from a URL** lets the plate fetch a direct HTTP or HTTPS file URL. The server should return HTTP 200 with `Content-Length` for the uncompressed TFT. On ESP8266 the example accepts HTTPS with certificate verification disabled. 

The updater reads the target model from the TFT header and asks the connected display for its model before entering upload mode. It supports `NX3224T024` (Basic), `NX3224F024` (Discovery), and `NX3224K024` (Enhanced). You can set `panel_model` under `haspone_tft` to enforce one of those models in YAML as well.

## How the hardware is used

| PCB connection | Role |
| --- | --- |
| D4 / GPIO2 | UART1 hardware TX to the Nextion. |
| D7 / GPIO13 | Hardware RX from the Nextion, using swapped UART0 in receive-only mode. |
| D6 / GPIO12 | Powers the Nextion at boot. The updater can cycle it after an interrupted transfer. |
| D1 mini USB | The ESP8266 ROM uses the normal UART0 pins for initial flashing and recovery. |
