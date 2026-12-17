"""Publish deterministic sensor scenarios through MQTT."""

from __future__ import annotations

import argparse
import json
import time

import paho.mqtt.client as mqtt

from simulate_device import build_reading


def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument(
        "--scenario",
        choices=("normal", "rising", "window", "spike", "error"),
        default="rising",
    )
    parser.add_argument("--device-id", default="esp32-mqtt-sim")
    parser.add_argument("--room", default="dorm-mqtt")
    parser.add_argument("--host", default="127.0.0.1")
    parser.add_argument("--port", type=int, default=1883)
    parser.add_argument("--username", default="")
    parser.add_argument("--password", default="")
    parser.add_argument("--count", type=int, default=12)
    parser.add_argument("--interval", type=float, default=1.0)
    parser.add_argument("--offline-after", type=int, default=0)
    args = parser.parse_args()
    if args.count < 1:
        parser.error("--count must be positive")
    if args.offline_after < 0 or args.offline_after > args.count:
        parser.error("--offline-after must be between 0 and --count")

    client = mqtt.Client(
        mqtt.CallbackAPIVersion.VERSION2,
        client_id=f"{args.device_id}-{int(time.time())}",
    )
    if args.username:
        client.username_pw_set(args.username, args.password)
    status_topic = f"home/{args.room}/{args.device_id}/status"
    data_topic = f"home/{args.room}/{args.device_id}/data"
    client.will_set(status_topic, "offline", qos=1, retain=True)
    client.connect(args.host, args.port, keepalive=30)
    client.loop_start()
    try:
        client.publish(status_topic, "online", qos=1, retain=True).wait_for_publish()
        for step in range(args.count):
            payload = build_reading(
                args.device_id,
                args.room,
                int(time.time()),
                step,
                args.scenario,
            )
            result = client.publish(
                data_topic,
                json.dumps(payload),
                qos=1,
                retain=False,
            )
            result.wait_for_publish()
            print(
                f"{args.device_id}: scenario={args.scenario} "
                f"aq={payload['aq_index']} status={payload['sensor_status']}"
            )
            if args.offline_after and step + 1 == args.offline_after:
                # Close the socket without MQTT DISCONNECT so the broker emits the will.
                client._sock_close()
                client.loop_stop()
                print(f"{args.device_id}: published offline through MQTT will")
                return
            if step + 1 < args.count:
                time.sleep(max(args.interval, 0.0))
        client.publish(status_topic, "offline", qos=1, retain=True).wait_for_publish()
    finally:
        if client.is_connected():
            client.disconnect()
        client.loop_stop()


if __name__ == "__main__":
    main()
