#!/bin/bash
# SENTRY Hub - one-shot installer for Raspberry Pi OS (user: environmentalhub)
set -e
echo "==> SENTRY Hub installer"

echo "==> Installing system packages"
sudo apt-get update
sudo apt-get install -y mosquitto mosquitto-clients python3-venv python3-pip \
                        python3-pyqt5 libqt5gui5

echo "==> Configuring Mosquitto broker"
sudo cp mosquitto-sentry.conf /etc/mosquitto/conf.d/sentry.conf
sudo systemctl enable mosquitto
sudo systemctl restart mosquitto
echo "    broker listening on 1883"

echo "==> Creating Python virtualenv"
python3 -m venv --system-site-packages venv
./venv/bin/pip install --upgrade pip
./venv/bin/pip install paho-mqtt Flask

echo "==> Installing systemd services"
sudo cp sentry-hub.service /etc/systemd/system/
sudo cp sentry-web.service /etc/systemd/system/
sudo systemctl daemon-reload
sudo systemctl enable sentry-web.service
sudo systemctl enable sentry-hub.service
sudo systemctl start sentry-web.service
sudo systemctl start sentry-hub.service

IP=$(hostname -I | awk '{print $1}')
echo ""
echo "======================================================"
echo " SENTRY Hub installed and running."
echo "   Web dashboard:   http://$IP:8080"
echo "   Broker:          $IP:1883"
echo "   Touchscreen app: running on the Pi display"
echo ""
echo " Point your ESP32 nodes at the broker:"
echo "   #define MQTT_BROKER \"mqtt://$IP:1883\""
echo "======================================================"
