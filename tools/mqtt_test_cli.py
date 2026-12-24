#!/usr/bin/env python3
"""
Phase 1 MQTT verification helper for AI Smart AC Assistant.

Usage examples:
  python3 tools/mqtt_test_cli.py --host 192.168.1.10 monitor
  python3 tools/mqtt_test_cli.py --host 192.168.1.10 send --power on --mode cool --temp 26 --fan auto
  python3 tools/mqtt_test_cli.py --host 192.168.1.10 test-suite
"""

import argparse
import json
import sys
import time
import uuid

try:
    import paho.mqtt.client as mqtt
except ImportError:
    print("Error: paho-mqtt is required. Install with: pip install paho-mqtt", file=sys.stderr)
    sys.exit(1)


def create_client(args):
    if hasattr(mqtt, "CallbackAPIVersion"):
        client = mqtt.Client(mqtt.CallbackAPIVersion.VERSION2)
    else:
        client = mqtt.Client()

    if args.username:
        client.username_pw_set(args.username, args.password or "")
    return client


def cmd_monitor(args):
    client = create_client(args)
    topic_filter = f"{args.prefix}/#"

    def on_connect(c, userdata, flags, rc, *extra):
        print(f"[Connected] broker={args.host}:{args.port} subscribing={topic_filter}")
        c.subscribe(topic_filter, qos=1)

    def on_message(c, userdata, msg):
        ts = time.strftime("%H:%M:%S")
        payload = msg.payload.decode("utf-8", errors="replace")
        print(f"[{ts}] {msg.topic}: {payload}")

    client.on_connect = on_connect
    client.on_message = on_message
    client.connect(args.host, args.port, keepalive=30)
    try:
        client.loop_forever()
    except KeyboardInterrupt:
        print("\nStopped.")


def publish_and_wait_ack(client, prefix, payload_str, wait_sec=3.0):
    received = []

    def on_message(c, userdata, msg):
        received.append((msg.topic, msg.payload.decode("utf-8", errors="replace")))

    client.on_message = on_message
    client.subscribe(f"{prefix}/ack", qos=1)
    client.subscribe(f"{prefix}/state", qos=1)
    client.loop_start()
    time.sleep(0.2)

    print(f"--> PUB {prefix}/cmd: {payload_str}")
    info = client.publish(f"{prefix}/cmd", payload_str, qos=1)
    info.wait_for_publish(timeout=5.0)

    deadline = time.time() + wait_sec
    while time.time() < deadline:
        if any(t.endswith("/ack") for t, _ in received):
            time.sleep(0.3)
            break
        time.sleep(0.05)

    client.loop_stop()
    for topic, body in received:
        print(f"<-- SUB {topic}: {body}")
    return received


def cmd_send(args):
    payload = {
        "command_id": args.command_id or f"cmd_{uuid.uuid4().hex[:8]}",
    }
    if args.power is not None:
        payload["power"] = args.power == "on"
    if args.mode:
        payload["mode"] = args.mode
    if args.temp is not None:
        payload["temperature"] = args.temp
    if args.fan:
        payload["fan_speed"] = args.fan
    if args.swing_v:
        payload["swing_v"] = args.swing_v
    if args.ttl is not None:
        payload["expires_at"] = int(time.time()) + args.ttl

    client = create_client(args)
    client.connect(args.host, args.port, keepalive=30)
    publish_and_wait_ack(client, args.prefix, json.dumps(payload), wait_sec=args.wait)
    client.disconnect()


def cmd_test_suite(args):
    client = create_client(args)
    client.connect(args.host, args.port, keepalive=30)

    dup_id = f"suite_{uuid.uuid4().hex[:6]}"
    cases = [
        (
            "1. Valid power ON cool 26C",
            json.dumps({
                "command_id": dup_id,
                "power": True,
                "mode": "cool",
                "temperature": 26,
                "fan_speed": "auto",
                "swing_v": "auto",
                "expires_at": int(time.time()) + 60,
            }),
        ),
        (
            "2. Duplicate command_id (expect status=duplicate)",
            json.dumps({
                "command_id": dup_id,
                "power": True,
                "temperature": 25,
            }),
        ),
        (
            "3. Expired command (expect status=expired)",
            json.dumps({
                "command_id": f"exp_{uuid.uuid4().hex[:6]}",
                "power": True,
                "temperature": 24,
                "expires_at": int(time.time()) - 120,
            }),
        ),
        (
            "4. Out-of-range temperature (expect status=invalid)",
            json.dumps({
                "command_id": f"oor_{uuid.uuid4().hex[:6]}",
                "power": True,
                "temperature": 99,
            }),
        ),
        (
            "5. Malformed JSON (expect status=invalid)",
            "{broken_json",
        ),
    ]

    for title, payload_str in cases:
        print(f"\n=== {title} ===")
        publish_and_wait_ack(client, args.prefix, payload_str, wait_sec=2.5)

    client.disconnect()


def main():
    parser = argparse.ArgumentParser(description="MQTT bench test CLI for AI Smart AC Assistant")
    parser.add_argument("--host", required=True, help="MQTT broker hostname or IP")
    parser.add_argument("--port", type=int, default=1883, help="MQTT broker port (default: 1883)")
    parser.add_argument("--username", default="", help="Optional MQTT username")
    parser.add_argument("--password", default="", help="Optional MQTT password")
    parser.add_argument("--prefix", default="home/ac", help="MQTT topic prefix (default: home/ac)")

    sub = parser.add_subparsers(dest="action", required=True)

    sub.add_parser("monitor", help="Subscribe and print all home/ac/# messages")

    p_send = sub.add_parser("send", help="Publish a single AC control command")
    p_send.add_argument("--command-id", default="", help="Custom command_id")
    p_send.add_argument("--power", choices=["on", "off"], default=None)
    p_send.add_argument("--mode", choices=["auto", "cool", "dry", "fan", "heat"], default=None)
    p_send.add_argument("--temp", type=int, default=None)
    p_send.add_argument("--fan", choices=["auto", "low", "medium", "high"], default=None)
    p_send.add_argument("--swing-v", dest="swing_v", default=None)
    p_send.add_argument("--ttl", type=int, default=None, help="Seconds from now for expires_at")
    p_send.add_argument("--wait", type=float, default=3.0, help="Seconds to wait for ACK")

    sub.add_parser("test-suite", help="Run Phase 1 MQTT acceptance test cases")

    args = parser.parse_args()
    if args.action == "monitor":
        cmd_monitor(args)
    elif args.action == "send":
        cmd_send(args)
    elif args.action == "test-suite":
        cmd_test_suite(args)


if __name__ == "__main__":
    main()
