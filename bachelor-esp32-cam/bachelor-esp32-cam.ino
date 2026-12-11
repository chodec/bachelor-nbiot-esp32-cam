#include <Arduino.h>
#include "ESP32QRCodeReader.h"
#include <WiFi.h>
#include "soc/soc.h"
#include "soc/rtc_cntl_reg.h"
#include "secrets.h"

#define LED_RED 15
#define LED_GREEN 2
#define PIR_ENTRANCE 12
#define PIR_EXIT 13

const char* ssid = SECRET_SSID;
const char* password = SECRET_PASSWORD;
const char* raspberryIP = "192.168.0.78";
const int tcpPort = 6000;

ESP32QRCodeReader reader(CAMERA_MODEL_AI_THINKER);

enum State { IDLE, WAITING_FOR_QR, AUTHORIZING, GRANTED, DENIED };
State currentState = IDLE;
const char* direction = "IN";
unsigned long stateStart = 0;
const unsigned long QR_TIMEOUT_MS = 30000;
const unsigned long AUTH_TIMEOUT_MS = 420000;
const unsigned long FILTER_MS = 250;
unsigned long entranceHighStart = 0;
unsigned long exitHighStart = 0;
bool sensorsArmed = false;

void setState(State state) {
  currentState = state;
  stateStart = millis();
}

void updateLeds() {
  bool blink = ((millis() / 250) % 2) != 0;
  digitalWrite(LED_RED, currentState == WAITING_FOR_QR || currentState == AUTHORIZING
    ? blink : currentState != GRANTED);
  digitalWrite(LED_GREEN, currentState == AUTHORIZING ? blink : currentState == GRANTED);
}

String escapeJson(const char* value, size_t length) {
  String result;
  for (size_t i = 0; i < length; ++i) {
    unsigned char c = value[i];
    if (c == '"' || c == '\\') {
      result += '\\';
      result += (char)c;
    } else if (c < 32) {
      char escaped[7];
      snprintf(escaped, sizeof(escaped), "\\u%04x", (unsigned int)c);
      result += escaped;
    } else {
      result += (char)c;
    }
  }
  return result;
}

State authorizeQr(const char* code, size_t length) {
  if (WiFi.status() != WL_CONNECTED) {
    Serial.println("[WiFi] Not connected");
    WiFi.reconnect();
    return DENIED;
  }
  WiFiClient client;
  if (!client.connect(raspberryIP, tcpPort, 1000)) {
    Serial.println("[TCP] Connection failed");
    return DENIED;
  }
  String request = "{\"code\":\"" + escapeJson(code, length)
    + "\",\"gate\":\"TUNNEL_1\",\"direction\":\"" + direction + "\"}\n";
  if (client.print(request) != request.length()) {
    client.stop();
    Serial.println("[TCP] Send failed");
    return DENIED;
  }
  String response;
  unsigned long started = millis();
  while (millis() - started < AUTH_TIMEOUT_MS) {
    updateLeds();
    while (client.available()) {
      char c = (char)client.read();
      if (c == '\n') {
        client.stop();
        Serial.printf("[TCP] %s\n", response.c_str());
        return response == "{\"status\":\"GRANTED\"}" ? GRANTED : DENIED;
      }
      if (response.length() >= 128) {
        client.stop();
        Serial.println("[TCP] Invalid response");
        return DENIED;
      }
      response += c;
    }
    if (!client.connected()) break;
    delay(30);
  }
  client.stop();
  Serial.println("[TCP] No definitive authorization response");
  return DENIED;
}

void setup() {
  #ifdef RTC_CNTL_BROWN_OUT_REG
    REG_WRITE(RTC_CNTL_BROWN_OUT_REG, 0);
  #endif
  Serial.begin(115200);
  pinMode(LED_RED, OUTPUT);
  pinMode(LED_GREEN, OUTPUT);
  pinMode(PIR_ENTRANCE, INPUT_PULLDOWN);
  pinMode(PIR_EXIT, INPUT_PULLDOWN);
  updateLeds();

  WiFi.mode(WIFI_STA);
  WiFi.setAutoReconnect(true);
  WiFi.begin(ssid, password);
  for (int i = 0; i < 15 && WiFi.status() != WL_CONNECTED; ++i) delay(500);
  if (WiFi.status() == WL_CONNECTED) {
    Serial.printf("[WiFi] Connected: %s\n", WiFi.localIP().toString().c_str());
  } else {
    Serial.println("[WiFi] Connection failed");
  }
  if (reader.setup() != SETUP_OK) {
    Serial.println("[CAMERA] Initialization failed");
    while (true) { updateLeds(); delay(100); }
  }
  reader.beginOnCore(1);
  unsigned long started = millis();
  while (millis() - started < 15000) {
    bool blink = ((millis() / 250) % 2) != 0;
    digitalWrite(LED_GREEN, millis() - started < 7500 && blink);
    digitalWrite(LED_RED, millis() - started >= 7500 && blink);
    delay(30);
  }
  setState(IDLE);
  Serial.println("[SYSTEM] Ready");
}

void loop() {
  unsigned long now = millis();
  bool entrance = digitalRead(PIR_ENTRANCE) == HIGH;
  bool exit = digitalRead(PIR_EXIT) == HIGH;
  QRCodeData qr;
  // Consume queued camera results even outside the QR scanning state.
  bool hasQr = reader.receiveQrCode(&qr, 0);

  switch (currentState) {
    case IDLE:
      if (!entrance && !exit) sensorsArmed = true;
      if (!sensorsArmed) break;
      if (entrance && exit) {
        sensorsArmed = false;
        entranceHighStart = exitHighStart = 0;
        Serial.println("[PIR] Ambiguous direction; waiting for sensors to clear");
        break;
      }
      if (!entrance) entranceHighStart = 0;
      else if (!entranceHighStart) entranceHighStart = now;
      if (!exit) exitHighStart = 0;
      else if (!exitHighStart) exitHighStart = now;
      if ((entranceHighStart && now - entranceHighStart >= FILTER_MS) ||
          (exitHighStart && now - exitHighStart >= FILTER_MS)) {
        direction = entrance ? "IN" : "OUT";
        sensorsArmed = false;
        entranceHighStart = exitHighStart = 0;
        setState(WAITING_FOR_QR);
        Serial.printf("[PIR] %s - waiting for QR\n", direction);
      }
      break;
    case WAITING_FOR_QR:
      if (now - stateStart >= QR_TIMEOUT_MS) {
        setState(IDLE);
      } else if (hasQr && qr.valid) {
        const char* code = (const char*)qr.payload;
        size_t length = strnlen(code, sizeof(qr.payload));
        if (length == 0 || length > 255) {
          Serial.println("[QR] Invalid length");
          setState(DENIED);
          break;
        }
        setState(AUTHORIZING);
        updateLeds();
        State result = authorizeQr(code, length);
        setState(result);
      }
      break;
    case AUTHORIZING:
      break;
    case GRANTED:
      if (now - stateStart >= 10000) setState(IDLE);
      break;
    case DENIED:
      if (now - stateStart >= 5000) setState(IDLE);
      break;
  }
  updateLeds();
  delay(30);
}
