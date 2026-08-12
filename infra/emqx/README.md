# EMQX MQTT Broker

EMQX is the production-oriented MQTT Broker candidate for VDA5050 testing.

Compose defaults to the pinned `emqx/emqx:5.10.4` image. Override it with `EMQX_IMAGE` when an explicitly tested image is required.

The project does not implement its own MQTT Broker. Broker responsibilities such as client sessions, QoS, persistence, authentication, clustering, and management UI are delegated to third-party software.

## Start

```bash
make emqx-up
```

## Stop

```bash
make emqx-down
```

## Logs

```bash
make emqx-logs
```

## Ports

Defaults:

| Purpose | Host port | Container port |
| --- | ---: | ---: |
| MQTT | 1884 | 1883 |
| WebSocket | 8083 | 8083 |
| Dashboard | 18083 | 18083 |

Dashboard:

```text
http://localhost:18083
```

Default credentials in `.env.example`:

```text
admin / public
```

## VDA5050 Topic Prefix

The current topic prefix remains:

```text
vda5050/v3
```

Example order topic:

```text
vda5050/v3/demo/sim-001/order
```

## C++ Publisher Smoke Test

Print the MQTT command:

```bash
make cpp-demo-mqtt-cli
```

If `mosquitto_pub` is installed locally, publish a demo VDA5050 order:

```bash
make emqx-up
./build/cpp/amr_demo_mqtt_cli --publish
```

This CLI-based publisher is only a test bridge. The production gateway should use a long-lived C++ MQTT client.

## Real C++ MQTT Smoke Test

Build and run the long-lived Paho MQTT C++ session against an isolated EMQX broker:

```bash
make mqtt-real-smoke
```

The smoke automatically selects free host ports when the configured EMQX ports are already in use. It publishes a VDA5050 order, receives vehicle states and requires the Kernel order to finish as `COMPLETED`.

## Broker Selection

- PoC lightweight default: Mosquitto
- Production-oriented testing: EMQX
