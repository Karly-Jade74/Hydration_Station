/* #include <WiFi.h>
#include <HTTPClient.h>
#include "alex_secrets.h"


String url = "http://" + String(SERVER_IP) + ":" + String(SERVER_PORT) + "/api/sensor-data";

int cleaningFillingFlag = 0; // 0 is filling, 1 is cleaning
double soapWeight = 20;

void setup() {
  Serial.begin(115200);

  WiFi.begin(SSID, PASSWORD);

  while (WiFi.status() != WL_CONNECTED) {
    delay(500);
    Serial.println("Connecting...");
  }

  Serial.println("Connected to WiFi");
}

void loop() {
  if (WiFi.status() == WL_CONNECTED) {
    HTTPClient http;

    http.begin(url);
    http.setTimeout(5000);
    http.addHeader("Content-Type", "application/json");
    http.addHeader("x-api-key", API_KEY);

    String body = "{\"cleaningOrFilling\": " + String(cleaningFillingFlag) + 
              ", \"soapWeight\": " + String(soapWeight) + "}";

    int httpResponseCode = http.POST(body);

    Serial.print("Response code: ");
    Serial.println(httpResponseCode);

    if (httpResponseCode > 0) {
      String response = http.getString();
      Serial.println(response);
    }

    http.end();
  } else {
    Serial.println("WiFi disconnected, reconnecting...");
    WiFi.begin(SSID, PASSWORD);
  }

  delay(1000);
} */

// ESP32 code for the Hydration Station.
//
// How it works:
//   - The Nano is the I2C controller (it also drives the LCD).
//   - The ESP32 listens on I2C address 0x08 (GPIO21 = SDA, GPIO22 = SCL).
//   - Each time the Nano sends "CYCLE_DONE", the ESP32 counts one soap use,
//     works out how much soap is left with an equation (no sensor), and POSTs
//     the result to the website at /api/sensor-data.
//   - After 150 uses it tells the website the soap needs changing.
//   - The use count is saved in the ESP32's flash memory, so it survives power loss.
//   - After refilling the soap, hold the ESP32's BOOT button for 3 seconds to reset the count.
//
// Needs alex_secrets.h in this same folder (kept out of GitHub on purpose):
//   #define SSID        "your-wifi-name"
//   #define PASSWORD    "your-wifi-password"
//   #define SERVER_IP   "192.168.x.x"   // the computer running the website backend
//   #define SERVER_PORT 4000
//   #define API_KEY     "your-api-key"

#include <Wire.h>
#include <WiFi.h>
#include <HTTPClient.h>
#include <Preferences.h>
#include "alex_secrets.h"

// ---------- I2C link with the Nano ----------
#define ESP32_I2C_ADDRESS 0x08   // must match ESP32_ADDRESS in the Nano code
#define I2C_SDA_PIN 21
#define I2C_SCL_PIN 22

// ---------- Soap equation settings (change these to fit your dispenser) ----------
const int    SOAP_USES_PER_REFILL = 150;     // send "change soap" after this many cycles
const double SOAP_FULL_ML         = 500.0;   // soap in a full container (mL)
const double SOAP_PER_CYCLE_ML    = SOAP_FULL_ML / SOAP_USES_PER_REFILL;  // mL used per cycle

// ---------- Refill reset button ----------
#define RESET_BUTTON_PIN 0        // the ESP32 board's built-in BOOT button
const unsigned long RESET_HOLD_MS = 3000;

String url = "http://" + String(SERVER_IP) + ":" + String(SERVER_PORT) + "/api/sensor-data";

Preferences storage;
int soapUses = 0;                 // cycles since the soap was last refilled

volatile bool messageReady = false;
char messageBuffer[33];

// ---------- Soap equation ----------
// soap left (mL) = full amount - uses x amount per use, never below 0
double soapRemainingMl() {
  double left = SOAP_FULL_ML - soapUses * SOAP_PER_CYCLE_ML;
  return left < 0 ? 0 : left;
}

// soap left as a percent of a full container
double soapRemainingPercent() {
  return 100.0 * soapRemainingMl() / SOAP_FULL_ML;
}

bool soapNeedsChange() {
  return soapUses >= SOAP_USES_PER_REFILL;
}

void saveSoapUses() {
  storage.putInt("soapUses", soapUses);
}

// ---------- I2C: runs automatically when the Nano sends something ----------
// Keep it short: no WiFi/HTTP in here, just copy the message and set a flag.
void onNanoMessage(int numBytes) {
  int i = 0;
  while (Wire.available() && i < 32) {
    messageBuffer[i++] = (char)Wire.read();
  }
  while (Wire.available()) Wire.read();  // drop anything too long
  messageBuffer[i] = '\0';
  messageReady = true;
}

// ---------- WiFi ----------
void connectWiFi() {
  Serial.print("Connecting to WiFi \"");
  Serial.print(SSID);
  Serial.print("\"");
  WiFi.begin(SSID, PASSWORD);
  unsigned long start = millis();
  while (WiFi.status() != WL_CONNECTED && millis() - start < 15000) {
    delay(500);
    Serial.print(".");
  }
  Serial.println();
  if (WiFi.status() == WL_CONNECTED) {
    Serial.print("Connected. ESP32 IP: ");
    Serial.println(WiFi.localIP());
    Serial.print("Sending to: ");
    Serial.println(url);
  } else {
    Serial.println("WiFi not connected yet (the Nano link still works). Will retry.");
  }
}

// ---------- Send to the website ----------
// cleaningOrFilling: 1 = cleaning, 0 = filling (same meaning as the original code)
void sendToWebsite(int cleaningOrFilling) {
  if (WiFi.status() != WL_CONNECTED) {
    Serial.println("Can't send: WiFi is down.");
    return;
  }

  HTTPClient http;
  http.begin(url);
  http.setTimeout(5000);
  http.addHeader("Content-Type", "application/json");
  http.addHeader("x-api-key", API_KEY);

  // soapWeight keeps the field name the website already expects,
  // but now holds the calculated soap left (mL) instead of a sensor reading.
  String body = "{\"cleaningOrFilling\": " + String(cleaningOrFilling) +
                ", \"soapWeight\": " + String(soapRemainingMl(), 1) +
                ", \"soapPercent\": " + String(soapRemainingPercent(), 1) +
                ", \"soapUses\": " + String(soapUses) +
                ", \"changeSoap\": " + String(soapNeedsChange() ? "true" : "false") + "}";

  int code = http.POST(body);
  Serial.print("POST ");
  Serial.print(body);
  Serial.print(" -> response code ");
  Serial.println(code);  // 200/201 = saved; negative = server not reachable
  if (code > 0) Serial.println(http.getString());
  http.end();
}

// ---------- A cleaning cycle finished ----------
void handleCycleDone() {
  soapUses++;
  saveSoapUses();

  Serial.print("Soap uses: ");
  Serial.print(soapUses);
  Serial.print("/");
  Serial.print(SOAP_USES_PER_REFILL);
  Serial.print("  soap left: ");
  Serial.print(soapRemainingMl(), 1);
  Serial.println(" mL");

  if (soapUses == SOAP_USES_PER_REFILL) {
    Serial.println(">>> CHANGE SOAP: 150 uses reached <<<");
  }

  sendToWebsite(1);
}

// ---------- Hold BOOT for 3 s after refilling the soap ----------
void checkRefillButton() {
  static unsigned long pressedSince = 0;
  static bool alreadyReset = false;

  if (digitalRead(RESET_BUTTON_PIN) == LOW) {          // pressed
    if (pressedSince == 0) pressedSince = millis();
    if (!alreadyReset && millis() - pressedSince >= RESET_HOLD_MS) {
      soapUses = 0;
      saveSoapUses();
      alreadyReset = true;
      Serial.println("Soap refilled: use count reset to 0.");
      sendToWebsite(0);                                 // update the website right away
    }
  } else {
    pressedSince = 0;
    alreadyReset = false;
  }
}

void setup() {
  Serial.begin(115200);
  delay(500);

  pinMode(RESET_BUTTON_PIN, INPUT_PULLUP);

  storage.begin("hydration", false);
  soapUses = storage.getInt("soapUses", 0);
  Serial.print("Soap uses since last refill: ");
  Serial.println(soapUses);

  Wire.onReceive(onNanoMessage);
  Wire.begin((uint8_t)ESP32_I2C_ADDRESS, I2C_SDA_PIN, I2C_SCL_PIN, 100000);
  Serial.println("Listening for the Nano on I2C address 0x08");

  connectWiFi();
}

void loop() {
  if (messageReady) {
    char msg[33];
    noInterrupts();
    strcpy(msg, messageBuffer);
    messageReady = false;
    interrupts();

    Serial.print("From Nano: ");
    Serial.println(msg);

    if (strcmp(msg, "CYCLE_DONE") == 0) {
      handleCycleDone();
    }
  }

  checkRefillButton();

  // Reconnect if WiFi drops, at most every 10 seconds.
  static unsigned long lastTry = 0;
  if (WiFi.status() != WL_CONNECTED && millis() - lastTry > 10000) {
    lastTry = millis();
    connectWiFi();
  }
}
