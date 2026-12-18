#pragma once

#include "Global.h"

#if defined(ESP32S3) || defined(CONFIG_IDF_TARGET_ESP32S3)
// Stub - Ethernet not supported on ESP32-S3
#elif defined(ESP32)
#include <Ethernet.h>

// W5500 pins (read from JSON settings, default values below)
// For ESP32-C6 use the standard Arduino SPI pins (variant esp32c6):
// SCK=21, MISO=20, MOSI=19, SS=18. GPIO 8 is onboard NeoPixel, 9-16 are
// usually reserved for SPI flash / strapping functions.
#if defined(ESP32C6) || defined(CONFIG_IDF_TARGET_ESP32C6)
#ifndef ETH_SCK_PIN
#define ETH_SCK_PIN   21  // ESP32-C6 default SCK (SPI2)
#endif
#ifndef ETH_MISO_PIN
#define ETH_MISO_PIN  20  // ESP32-C6 default MISO (SPI2)
#endif
#ifndef ETH_MOSI_PIN
#define ETH_MOSI_PIN  19  // ESP32-C6 default MOSI (SPI2)
#endif
#ifndef ETH_CS_PIN
#define ETH_CS_PIN    18  // ESP32-C6 default SS (SPI2)
#endif
#ifndef ETH_INT_PIN
#define ETH_INT_PIN   4   // INT W5500
#endif
#ifndef ETH_RST_PIN
#define ETH_RST_PIN   -1  // RST W5500 (not used)
#endif
#ifndef ETH_POWER_PIN
#define ETH_POWER_PIN -1  // W5500 power control (if key exists)
#endif
#else
#ifndef ETH_SCK_PIN
#define ETH_SCK_PIN   6
#endif
#ifndef ETH_MISO_PIN
#define ETH_MISO_PIN  5
#endif
#ifndef ETH_MOSI_PIN
#define ETH_MOSI_PIN  7
#endif
#ifndef ETH_CS_PIN
#define ETH_CS_PIN    10
#endif
#ifndef ETH_INT_PIN
#define ETH_INT_PIN   4
#endif
#ifndef ETH_RST_PIN
#define ETH_RST_PIN   -1
#endif
#ifndef ETH_POWER_PIN
#define ETH_POWER_PIN -1
#endif
#endif

#elif defined(ESP8266)
#include <Ethernet.h>
#endif

// Ethernet connection status
enum EthernetStatus {
    ETH_DISCONNECTED = 0,
    ETH_CONNECTING = 1,
    ETH_CONNECTED = 2,
    ETH_GOT_IP = 3
};

// Ethernet initialization (W5500). Called only when useEthernet == 1.
// Returns true if Ethernet got a valid IP (DHCP or static), false otherwise.
bool ethernetInit();

// Retry Ethernet initialization (e.g. after router reboot). Returns true on success.
bool ethernetRetry();

// Full Ethernet deinitialization (stop ETH, free SPI/GPIO).
void ethEnd();

// Check Ethernet connection
bool isEthernetConnected();

// Get Ethernet IP address
String getEthernetIP();

// Get Ethernet MAC address
String getEthernetMAC();

// Get Ethernet status
EthernetStatus getEthernetStatus();

// Ethernet event handler (Ethernet library does not use WiFi events)
// void onEthEvent(WiFiEvent_t event);

// Check Ethernet connection (internal function)
void checkEthernetConnection();