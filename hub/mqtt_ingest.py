"""
SENTRY Hub - MQTT ingest.
Subscribes to every node's data + status topics and feeds the store.

Topics (published by the ESP32 nodes):
    sentry/<node_id>/data     full JSON state, every ~3s
    sentry/<node_id>/status   "online" / "offline"  (retained, Last Will)
"""
import json
import os
import threading
import time

import paho.mqtt.client as mqtt

from store import store

BROKER_HOST = "localhost"     # broker runs on the Pi itself
BROKER_PORT = 1883

TOPIC_DATA = "sentry/+/data"
TOPIC_STATUS = "sentry/+/status"


def _node_from_topic(topic):
    # sentry/closet1/data -> closet1
    parts = topic.split("/")
    return parts[1] if len(parts) >= 3 else None


def on_connect(client, userdata, flags, rc):
    if rc == 0:
        print("[mqtt] connected to broker")
        client.subscribe([(TOPIC_DATA, 0), (TOPIC_STATUS, 1)])
        print("[mqtt] subscribed to sentry/+/data and sentry/+/status")
    else:
        print("[mqtt] connect failed rc=", rc)


def on_message(client, userdata, msg):
    node = _node_from_topic(msg.topic)
    if not node:
        return
    payload = msg.payload.decode("utf-8", "ignore").strip()

    if msg.topic.endswith("/status"):
        store.on_status(node, payload)
        print(f"[mqtt] {node} status -> {payload}")
        return

    # data topic: parse JSON
    try:
        data = json.loads(payload)
    except json.JSONDecodeError:
        print(f"[mqtt] bad JSON from {node}: {payload[:80]}")
        return
    store.on_message(node, data)


def on_disconnect(client, userdata, rc):
    print("[mqtt] disconnected rc=", rc, "- will auto-reconnect")


def _timeout_loop():
    """Mark nodes offline if they stop publishing."""
    while True:
        store.tick()
        time.sleep(5)


def start(client_id=None):
    # Each process needs its own client_id, or the broker will disconnect one
    # when the other connects with the same id.
    if client_id is None:
        client_id = f"sentry-hub-{os.getpid()}"
    client = mqtt.Client(client_id=client_id)
    client.on_connect = on_connect
    client.on_message = on_message
    client.on_disconnect = on_disconnect
    client.reconnect_delay_set(min_delay=1, max_delay=10)

    threading.Thread(target=_timeout_loop, daemon=True).start()

    while True:
        try:
            client.connect(BROKER_HOST, BROKER_PORT, keepalive=30)
            break
        except Exception as e:
            print("[mqtt] broker not reachable, retrying:", e)
            time.sleep(3)

    client.loop_start()
    return client


if __name__ == "__main__":
    start()
    print("[mqtt] ingest running. Ctrl-C to stop.")
    try:
        while True:
            time.sleep(1)
    except KeyboardInterrupt:
        pass
