"""
USB bridge for the Hydration Station (use this if the ESP32 isn't working).

The Nano is plugged into this computer by USB. This program reads what the Nano
prints, and when a cleaning cycle finishes it sends the data to the website,
the same way the ESP32 code would:
  - counts soap uses with an equation (no sensor), saved in soap_count.json
  - sends "changeSoap": true after 150 uses

Setup (once):   pip3 install pyserial requests
Run:            DEVICE_API_KEY="your-key" python3 usb_bridge.py
After refilling the soap:   python3 usb_bridge.py --reset
"""

import json
import os
import sys
import time

import requests
import serial
import serial.tools.list_ports

# ---------- Settings ----------
SERIAL_PORT = None          # None = find the Nano automatically (a "usbserial" port)
BAUD = 9600                 # must match Serial.begin(9600) in the Nano code
SERVER_URL = "http://localhost:4000/api/sensor-data"  # backend on this same computer
API_KEY = os.environ.get("DEVICE_API_KEY", "")

CYCLE_DONE_TEXT = "Rinse 4 done -> Complete"  # what the Nano prints at the end of a cycle

SOAP_USES_PER_REFILL = 150
SOAP_FULL_ML = 500.0
SOAP_PER_CYCLE_ML = SOAP_FULL_ML / SOAP_USES_PER_REFILL

COUNT_FILE = os.path.join(os.path.dirname(os.path.abspath(__file__)), "soap_count.json")


def load_uses():
    try:
        with open(COUNT_FILE) as f:
            return json.load(f)["soapUses"]
    except (FileNotFoundError, KeyError, json.JSONDecodeError):
        return 0


def save_uses(uses):
    with open(COUNT_FILE, "w") as f:
        json.dump({"soapUses": uses}, f)


def soap_left_ml(uses):
    return max(0.0, SOAP_FULL_ML - uses * SOAP_PER_CYCLE_ML)


def send(uses, cleaning_or_filling=1):
    body = {
        "cleaningOrFilling": cleaning_or_filling,
        "soapWeight": round(soap_left_ml(uses), 1),
        "soapPercent": round(100 * soap_left_ml(uses) / SOAP_FULL_ML, 1),
        "soapUses": uses,
        "changeSoap": uses >= SOAP_USES_PER_REFILL,
    }
    try:
        r = requests.post(SERVER_URL, json=body, headers={"x-api-key": API_KEY}, timeout=5)
        print(f"POST {body} -> {r.status_code} {r.text[:200]}")
    except requests.RequestException as e:
        print(f"Couldn't reach the website ({e}). Is the backend running?")


def find_port():
    if SERIAL_PORT:
        return SERIAL_PORT
    for p in serial.tools.list_ports.comports():
        if "usbserial" in p.device or "wchusbserial" in p.device:
            return p.device
    sys.exit("No Nano found. Plug it in by USB, or set SERIAL_PORT at the top of this file.")


def main():
    if "--reset" in sys.argv:
        save_uses(0)
        print("Soap count reset to 0.")
        send(0, cleaning_or_filling=0)
        return

    if not API_KEY:
        print("Warning: DEVICE_API_KEY isn't set, so the website may reject the data.")

    uses = load_uses()
    port = find_port()
    print(f"Listening to the Nano on {port}. Soap uses so far: {uses}/{SOAP_USES_PER_REFILL}")

    with serial.Serial(port, BAUD, timeout=1) as nano:
        time.sleep(2)  # the Nano restarts when the port opens
        while True:
            line = nano.readline().decode(errors="ignore").strip()
            if not line:
                continue
            print("Nano:", line)
            if CYCLE_DONE_TEXT in line:
                uses += 1
                save_uses(uses)
                print(f"Soap uses: {uses}/{SOAP_USES_PER_REFILL}, soap left: {soap_left_ml(uses):.1f} mL")
                if uses == SOAP_USES_PER_REFILL:
                    print(">>> CHANGE SOAP: 150 uses reached <<<")
                send(uses)


if __name__ == "__main__":
    try:
        main()
    except KeyboardInterrupt:
        print("\nStopped.")
