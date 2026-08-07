#pragma once
#include <Arduino.h>

/* ---- board wiring (original ESP32) -------------------------------------- */
#define PIN_DTR_MIRROR     4     // DTR mirror -> optional 0.1uF -> target /RESET 
#define PIN_RTS_MIRROR     18    // RTS mirror -> boot-strap / 2nd control line
#define PIN_TARGET_RX      16    // UART2 RX <- target TX
#define PIN_TARGET_TX      17    // UART2 TX -> target RX
#define TargetSerial       Serial2

/* 1 = faithful active-low mirror; set 0 only for a target wired the other way. */
#define DTR_ACTIVE_LOW     1
#define RTS_ACTIVE_LOW     1

#define AP_FALLBACK_SSID   "ESP32-EZLink-Setup"
#define AP_FALLBACK_PASS   "ezlink1234"

#define LOGT(tag, fmt, ...) \
  Serial.printf("[%9.3f %-4s] " fmt "\r\n", millis() / 1000.0, tag, ##__VA_ARGS__)

/* ---- persisted settings (NVS) ------------------------------------------- */
struct Config {
  String   ssid;                    
  String   pass;
  String   btName  = "ESP32-EZLink";
  uint16_t tcpPort = 2217;
  uint32_t defBaud = 115200;        
};
extern Config cfg;

void configLoad();  
void configSave();   
