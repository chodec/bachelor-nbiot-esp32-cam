#include <Arduino.h>
#include "ESP32QRCodeReader.h"
#include <WiFi.h>
#include "soc/soc.h"
#include "soc/rtc_cntl_reg.h"
#include "secrets.h"

#define LED_RED    15   
#define LED_GREEN  2   

#define PIR_ENTRANCE 12  
#define PIR_EXIT     13  

const char* ssid = SECRET_SSID;
const char* password = SECRET_PASSWORD;
const char* raspberryIP = "192.168.0.78"; 
const int tcpPort = 6000;                  

ESP32QRCodeReader reader(CAMERA_MODEL_AI_THINKER);

enum State { IDLE, WAITING_FOR_QR, GRANTED };
State currentState = IDLE;

unsigned long waitStartTime = 0;
const unsigned long TIMEOUT_MS = 30000; 

unsigned long entranceHighStart = 0;
unsigned long exitHighStart = 0;
const unsigned long FILTER_MS = 250; 

void onQrCodeTask(void *pvParameters) {
  struct QRCodeData qrCodeData;
  while (true) {
    if (currentState == WAITING_FOR_QR) {
      if (reader.receiveQrCode(&qrCodeData, 90)) {
        if (qrCodeData.valid) {
          Serial.printf("\n>>> [QR OK] Scanned: %s <<<\n", (const char *)qrCodeData.payload);
          
          if (WiFi.status() == WL_CONNECTED) {
            WiFiClient client;
            Serial.println("[TCP] Connecting to Raspberry...");
            
            if (client.connect(raspberryIP, tcpPort, 1000)) {
              String payload = "{\"code\":\"" + String((const char *)qrCodeData.payload) + "\",\"gate\":\"TUNNEL_1\"}\n";
              client.print(payload);
              client.stop();
              Serial.println("[TCP] Data successfully sent.");
            } else {
              Serial.println("[TCP] Connection to Raspberry failed.");
            }
          }

          currentState = GRANTED;
          waitStartTime = millis();
        }
      }
    }
    vTaskDelay(30 / portTICK_PERIOD_MS); 
  }
}

void setup() {
  #ifdef RTC_CNTL_BROWN_OUT_REG
    REG_WRITE(RTC_CNTL_BROWN_OUT_REG, 0);
  #endif

  Serial.begin(115200);
  delay(2000);
  Serial.println("\n--- TCP TUNNEL SYSTEM RUNNING ---");

  pinMode(LED_RED, OUTPUT);
  pinMode(LED_GREEN, OUTPUT);
  
  digitalWrite(LED_RED, LOW);
  digitalWrite(LED_GREEN, LOW);
  
  pinMode(PIR_ENTRANCE, INPUT_PULLDOWN);
  pinMode(PIR_EXIT, INPUT_PULLDOWN);

  Serial.printf("[WiFi] Connecting to %s ", ssid);
  WiFi.begin(ssid, password);
  int attempts = 0;
  while (WiFi.status() != WL_CONNECTED && attempts < 15) {
    delay(500);
    Serial.print(".");
    attempts++;
  }
  if (WiFi.status() == WL_CONNECTED) {
    Serial.printf("\n[WiFi] Connected! IP: %s\n", WiFi.localIP().toString().c_str());
  } else {
    Serial.println("\n[WiFi] Connection failed, running in offline mode.");
  }

  if (reader.setup() == SETUP_OK) {
    Serial.println("[OK] Camera hardware configuration successful.");
  } else {
    Serial.println("[!!!] HARDWARE CAMERA INIT FAILED!");
  }

  reader.beginOnCore(1);
  xTaskCreate(onQrCodeTask, "onQrCode", 4096, NULL, 5, NULL); 
  
  Serial.println("[HARDWARE] Calibrating sensors...");
  unsigned long startStabilization = millis();
  
  while(millis() - startStabilization < 7500) {
    digitalWrite(LED_GREEN, HIGH); delay(250);
    digitalWrite(LED_GREEN, LOW);  delay(250);
  }
  while(millis() - startStabilization < 15000) {
    digitalWrite(LED_RED, HIGH); delay(250);
    digitalWrite(LED_RED, LOW);  delay(250);
  }

  Serial.println("\n[SYSTEM] >>> READY: WAITING FOR VEHICLE (IDLE) <<<");
}

void loop() {
  unsigned long now = millis();
  bool motionEntrance = false;
  bool motionExit = false;

  if (digitalRead(PIR_ENTRANCE) == HIGH) {
    if (entranceHighStart == 0) entranceHighStart = now;
    else if (now - entranceHighStart >= FILTER_MS) motionEntrance = true;
  } else {
    entranceHighStart = 0;
  }

  if (digitalRead(PIR_EXIT) == HIGH) {
    if (exitHighStart == 0) exitHighStart = now;
    else if (now - exitHighStart >= FILTER_MS) motionExit = true;
  } else {
    exitHighStart = 0;
  }

  switch (currentState) {
    case IDLE:
      digitalWrite(LED_RED, HIGH); 
      digitalWrite(LED_GREEN, LOW);

      if (motionEntrance) {
        Serial.println("\n[MOTION] Vehicle detected.");
        Serial.println("[STATE] -> WAITING FOR QR CODE");
        currentState = WAITING_FOR_QR;
        waitStartTime = now;
        entranceHighStart = 0; 
        delay(1500); 
      }
      break;

    case WAITING_FOR_QR:
      digitalWrite(LED_GREEN, LOW);
      digitalWrite(LED_RED, (now / 250) % 2); 

      if (now - waitStartTime > TIMEOUT_MS) {
        Serial.println("\n[TIMEOUT] Time expired. Closing.");
        currentState = IDLE;
      }
      break;

    case GRANTED:
      digitalWrite(LED_RED, LOW); 
      digitalWrite(LED_GREEN, HIGH); 

      if (motionExit) {
        Serial.println("\n[MOTION] Vehicle passed exit. Closing.");
        currentState = IDLE;
        exitHighStart = 0;
        delay(4000); 
      } 
      else if (now - waitStartTime > 10000) {
        Serial.println("\n[SAFETY] Vehicle did not leave. Auto-closing.");
        currentState = IDLE;
      }
      break;
  }
  delay(30); 
}
