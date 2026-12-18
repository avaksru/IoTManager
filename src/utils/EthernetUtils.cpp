#include <SPI.h>
#include "utils/EthernetUtils.h"
#include "utils/SerialPrint.h"
#include "utils/JsonUtils.h"

// For ESP32-S3 and esp32_4mb3f use stubs (incompatibility with platform version)
#if defined(ESP32S3) || defined(CONFIG_IDF_TARGET_ESP32S3) || defined(esp32_4mb3f)

static EthernetStatus ethStatus = ETH_DISCONNECTED;
static bool ethInitialized = false;

bool ethernetInit() {
    ethInitialized = false;
    SerialPrint("w", "ETH", "Ethernet not supported on this platform");
    return false;
}

bool ethernetRetry() {
    return false;
}

void ethEnd() {
    ethInitialized = false;
    ethStatus = ETH_DISCONNECTED;
    SerialPrint("w", "ETH", "Ethernet not supported on this platform");
}

bool isEthernetConnected() {
    return false;
}

String getEthernetIP() {
    return "";
}

String getEthernetMAC() {
    return "";
}

EthernetStatus getEthernetStatus() {
    return ETH_DISCONNECTED;
}

void checkEthernetConnection() {
    // Not supported
}

void onEthEvent(WiFiEvent_t event) {
    // Not supported
}

#elif defined(ESP32) || defined(ESP32C6) || defined(CONFIG_IDF_TARGET_ESP32C6)

#include <Ethernet.h>

static EthernetStatus ethStatus = ETH_DISCONNECTED;
static bool ethInitialized = false;
static bool ethConnected = false;
static String ethIP = "";
static String ethMAC = "";

// MAC address for ESP32C6 W5500 Ethernet (default if not configured)
static uint8_t mac[6] = {0x02, 0x00, 0x00, 0x00, 0x00, 0xC6};

// Retry/fallback state
static bool ethDhcpFailed = false;      // true if DHCP failed and we are using fallback or waiting
static bool ethStaticFallback = false;  // true if running on static fallback after DHCP failure
static bool ethLinkUp = false;          // last known link state
static unsigned long ethLastRetry = 0;  // last DHCP retry attempt
static const unsigned long ETH_RETRY_INTERVAL_MS = 30000UL;

// Сохраняет Ethernet-IP/MAC и обновляет общее поле "ip" в зависимости от
// предпочтительного интерфейса. Запускает MQTT один раз.
static void saveEthernetIPAndInitMqtt() {
    jsonWriteStr_(settingsFlashJson, "ethIP", ethIP);
    jsonWriteStr_(settingsFlashJson, "ethMAC", ethMAC);
    String pref = jsonReadStr(settingsFlashJson, "prefInterface");
    pref.toLowerCase();
    bool wifiUp = (WiFi.status() == WL_CONNECTED);
    if (!wifiUp || pref == "eth" || pref == "ethernet") {
        jsonWriteStr(settingsFlashJson, "ip", ethIP);
    }
    mqttInit();
}

// Ethernet event handler
void onEthEvent(WiFiEvent_t event) {
    switch (event) {
        case ARDUINO_EVENT_ETH_START: {
            SerialPrint("i", "ETH", "Ethernet started");
            ethStatus = ETH_CONNECTING;
            // Setting hostname
            String deviceName = jsonReadStr(settingsFlashJson, "name");  
            deviceName.trim();
            // Hostname setting not supported for W5500 SPI Ethernet;
            break;
        }
           
        case ARDUINO_EVENT_ETH_CONNECTED:
            SerialPrint("i", "ETH", "Ethernet connected");
            ethConnected = true;
            ethStatus = ETH_CONNECTED;
            break;
           
        case ARDUINO_EVENT_ETH_GOT_IP:
            ethIP = Ethernet.localIP().toString();
            ethMAC = "";
            for (int i = 0; i < 6; i++) {
                if (i > 0) ethMAC += ":";
                ethMAC += String(mac[i], HEX);
            }
            ethMAC.toUpperCase();
            ethStatus = ETH_GOT_IP;
            SerialPrint("i", "ETH", "Got IP: " + ethIP);
            SerialPrint("i", "ETH", "MAC: " + ethMAC);
            
            // Save IP to settings and start MQTT if needed
            saveEthernetIPAndInitMqtt();
            break;
           
        case ARDUINO_EVENT_ETH_DISCONNECTED:
            SerialPrint("e", "ETH", "Ethernet disconnected");
            ethConnected = false;
            ethStatus = ETH_DISCONNECTED;
            ethIP = "";
            break;
           
        case ARDUINO_EVENT_ETH_STOP:
            SerialPrint("e", "ETH", "Ethernet stopped");
            ethConnected = false;
            ethStatus = ETH_DISCONNECTED;
            ethIP = "";
            break;
           
        default:
            break;
    }
}

static bool applyStaticEthernetConfig(const String& ethIpStr, String ethGatewayStr, String ethSubnetStr, String ethDnsStr) {
    if (ethGatewayStr.length() == 0 || ethGatewayStr == "0.0.0.0") {
        IPAddress ip;
        ip.fromString(ethIpStr);
        ip[3] = 1;
        ethGatewayStr = ip.toString();
    }
    if (ethSubnetStr.length() == 0 || ethSubnetStr == "0.0.0.0") {
        ethSubnetStr = "255.255.255.0";
    }
    if (ethDnsStr.length() == 0 || ethDnsStr == "0.0.0.0") {
        ethDnsStr = ethGatewayStr;
    }

    IPAddress ip, gateway, subnet, dns;
    if (!ip.fromString(ethIpStr) || ip == INADDR_NONE || ip.toString() == "0.0.0.0") {
        SerialPrint("e", "ETH", "Invalid static IP: " + ethIpStr);
        return false;
    }
    gateway.fromString(ethGatewayStr);
    subnet.fromString(ethSubnetStr);
    dns.fromString(ethDnsStr);

    SerialPrint("i", "ETH", "Using STATIC IP: " + ethIpStr + ", GW: " + ethGatewayStr + ", MASK: " + ethSubnetStr + ", DNS: " + ethDnsStr);
    Ethernet.begin(mac, ip, dns, gateway, subnet);
    return true;
}

extern char iotm_dhcp_hostname[32];

static void applyDhcpHostName() {
    String n = jsonReadStr(settingsFlashJson, "name");
    String clean;
    for (size_t i = 0; i < n.length() && clean.length() < 31; i++) {
        char c = n[i];
        if (isalnum((unsigned char)c) || c == '-') clean += c;
        else if (c == '_' || c == ' ') clean += '-';
    }
    strncpy(iotm_dhcp_hostname, clean.c_str(), sizeof(iotm_dhcp_hostname) - 1);
    iotm_dhcp_hostname[sizeof(iotm_dhcp_hostname) - 1] = 0;
}

static bool startEthernetDhcp(int maxAttempts) {
    applyDhcpHostName();
    for (int attempt = 1; attempt <= maxAttempts; ++attempt) {
        SerialPrint("i", "ETH", "Ethernet.begin DHCP attempt " + String(attempt) + " of " + String(maxAttempts));
        // Use explicit short timeout (2s total, 500ms response wait) to avoid blocking watchdog
        int ret = Ethernet.begin(mac, 2000UL, 500UL);
        if (ret == 1) {
            return true;
        }
        SerialPrint("w", "ETH", "Ethernet.begin DHCP attempt " + String(attempt) + " failed");
        if (attempt < maxAttempts) {
            unsigned long waitStart = millis();
            while (millis() - waitStart < 500) {
                delay(10);
                yield();
            }
        }
    }
    return false;
}

bool ethernetInit() {
    if (ethInitialized && isEthernetConnected()) {
        SerialPrint("i", "ETH", "Ethernet already initialized and connected");
        return true;
    }

    SerialPrint("i", "ETH", "Initializing W5500 Ethernet...");

    // Reset fallback flags on fresh init
    ethDhcpFailed = false;
    ethStaticFallback = false;

    // Read all W5500 pins from JSON settings (with default values from header)
    int sckPin   = ETH_SCK_PIN;
    int misoPin  = ETH_MISO_PIN;
    int mosiPin  = ETH_MOSI_PIN;
    int csPin    = ETH_CS_PIN;
    int intPin   = ETH_INT_PIN;
    int rstPin   = ETH_RST_PIN;
    int pwrPin   = ETH_POWER_PIN;
    
    jsonRead(settingsFlashJson, "ethSckPin", sckPin);
    jsonRead(settingsFlashJson, "ethMisoPin", misoPin);
    jsonRead(settingsFlashJson, "ethMosiPin", mosiPin);
    jsonRead(settingsFlashJson, "ethCsPin", csPin);
    jsonRead(settingsFlashJson, "ethIntPin", intPin);
    jsonRead(settingsFlashJson, "ethRstPin", rstPin);
    jsonRead(settingsFlashJson, "ethPowerPin", pwrPin);
    
    // On ESP32C6 avoid USB pins (18/19) and invalid SPI pins; fall back to defaults
#if defined(ESP32C6) || defined(CONFIG_IDF_TARGET_ESP32C6)
    auto isValidSpiPin = [](int pin) -> bool {
        // GPIO 10, 11, 12 are reserved for SPI flash on ESP32-C6 and cannot be used as user GPIO
        return pin >= 0 && pin <= 22 && pin != 10 && pin != 11 && pin != 12 && pin != 18 && pin != 19;
    };
    if (!isValidSpiPin(sckPin) || !isValidSpiPin(misoPin) || !isValidSpiPin(mosiPin) || !isValidSpiPin(csPin)) {
        SerialPrint("w", "ETH", "Invalid SPI pins from settings, using ESP32C6 defaults");
        sckPin  = ETH_SCK_PIN;
        misoPin = ETH_MISO_PIN;
        mosiPin = ETH_MOSI_PIN;
        csPin   = ETH_CS_PIN;
        intPin  = ETH_INT_PIN;
    }
#endif
    
    SerialPrint("i", "ETH", "SCK: " + String(sckPin) + ", MISO: " + String(misoPin) + ", MOSI: " + String(mosiPin));
    SerialPrint("i", "ETH", "CS: " + String(csPin) + ", INT: " + String(intPin) + ", RST: " + String(rstPin) + ", PWR: " + String(pwrPin));
    
    // Power management for W5500 (if power pin is set)
    if (pwrPin >= 0) {
        pinMode(pwrPin, OUTPUT);
        digitalWrite(pwrPin, HIGH);   // Turn on W5500 power
        delay(50);                    // Give the chip time to start
        SerialPrint("i", "ETH", "W5500 power ON (GPIO " + String(pwrPin) + ")");
    }
    
    // Hardware reset W5500 (if reset pin is set)
    if (rstPin >= 0) {
        pinMode(rstPin, OUTPUT);
        digitalWrite(rstPin, LOW);
        delay(10);
        digitalWrite(rstPin, HIGH);
        delay(10);                    // Wait for W5500 to come out of reset
        SerialPrint("i", "ETH", "W5500 reset pulse on GPIO " + String(rstPin));
    }
    
    // SPI initialization for W5500 with user-defined pins
    SPI.begin(sckPin, misoPin, mosiPin, csPin);
    // Use conservative SPI speed for W5500 (4 MHz) and correct mode
    SPI.beginTransaction(SPISettings(4000000, MSBFIRST, SPI_MODE0));
    SPI.endTransaction();
    SerialPrint("i", "ETH", "SPI initialized for W5500 (4 MHz, MODE0)");
    
    // Explicitly configure CS as output and set HIGH before Ethernet.init()
    pinMode(csPin, OUTPUT);
    digitalWrite(csPin, HIGH);
    
    // Tell Ethernet library which CS pin to use
    Ethernet.init(csPin);
    SerialPrint("i", "ETH", "Ethernet CS pin set to GPIO " + String(csPin));
    
    // Probe W5500 chip directly via its internal W5100 driver
    // VERSIONR_W5500 (0x0039) should read 0x04 for W5500
    SPI.beginTransaction(SPISettings(4000000, MSBFIRST, SPI_MODE0));
    digitalWrite(csPin, LOW);
    SPI.transfer(0x00);  // address high
    SPI.transfer(0x39);  // address low (VERSIONR)
    SPI.transfer(0x00);  // control byte: common register read
    uint8_t version = SPI.transfer(0x00);
    digitalWrite(csPin, HIGH);
    SPI.endTransaction();
    SerialPrint("i", "ETH", "W5500 VERSIONR read: 0x" + String(version, HEX) + " (expected 0x04)");
    
    // Read PHYCFGR (0x002E) for link status
    SPI.beginTransaction(SPISettings(4000000, MSBFIRST, SPI_MODE0));
    digitalWrite(csPin, LOW);
    SPI.transfer(0x00);  // address high
    SPI.transfer(0x2E);  // address low (PHYCFGR)
    SPI.transfer(0x00);  // common register read
    uint8_t phyStatus = SPI.transfer(0x00);
    digitalWrite(csPin, HIGH);
    SPI.endTransaction();
    SerialPrint("i", "ETH", "W5500 PHYCFGR read: 0x" + String(phyStatus, HEX) + " (bit0=link)");
    
    // Reduce W5x00 retransmission timeout so TCP/UDP ops do not block too long
    // (this affects W5500 internal retry, not the blocking DHCP loop)
    Ethernet.setRetransmissionTimeout(200);  // 200 ms
    Ethernet.setRetransmissionCount(3);      // 3 retries
    SerialPrint("i", "ETH", "W5500 retransmission timeout reduced");
    
    // Read optional static IP configuration from settings.
    // Поддерживаем разные варианты написания ключей (с учётом регистра),
    // чтобы работали и ранее сохранённые профили.
    String ethIpStr = jsonReadStr(settingsFlashJson, "ethIP");
    if (ethIpStr.length() == 0) {
        ethIpStr = jsonReadStr(settingsFlashJson, "ethIp");
    }
    String ethGatewayStr = jsonReadStr(settingsFlashJson, "ethGateway");
    String ethSubnetStr = jsonReadStr(settingsFlashJson, "ethSubnet");
    String ethDnsStr = jsonReadStr(settingsFlashJson, "ethDNS");
    if (ethDnsStr.length() == 0) {
        ethDnsStr = jsonReadStr(settingsFlashJson, "ethDns1");
    }
    if (ethDnsStr.length() == 0) {
        ethDnsStr = jsonReadStr(settingsFlashJson, "ethDns2");
    }

    // Выбор между DHCP и статикой:
    // - ethDhcp == 1  -> DHCP, при неудаче fallback к статике (если ethIp задан)
    // - ethDhcp == 0  -> статика (требуется ethIp)
    // - ethDhcp отсутствует -> обратная совместимость: статика, если ethIp задан, иначе DHCP.
    bool ethDhcp = false;
    jsonRead(settingsFlashJson, "ethDhcp", ethDhcp);
    bool hasStaticIP = ethIpStr.length() > 0 && ethIpStr != "0.0.0.0" && ethIpStr != "null";
    bool useStaticIP = hasStaticIP && !ethDhcp;
    bool ethStarted = false;
    const int maxAttempts = 3;

    if (useStaticIP) {
        SerialPrint("i", "ETH", "Using STATIC IP mode");
        ethStarted = applyStaticEthernetConfig(ethIpStr, ethGatewayStr, ethSubnetStr, ethDnsStr);
    } else if (ethDhcp) {
        SerialPrint("i", "ETH", "Using DHCP for W5500");
        ethStarted = startEthernetDhcp(maxAttempts);
        if (!ethStarted && hasStaticIP) {
            SerialPrint("w", "ETH", "DHCP failed, falling back to static IP");
            ethStarted = applyStaticEthernetConfig(ethIpStr, ethGatewayStr, ethSubnetStr, ethDnsStr);
            ethStaticFallback = ethStarted;
            ethDhcpFailed = !ethStarted;
        } else {
            ethDhcpFailed = !ethStarted;
            ethStaticFallback = false;
        }
    } else {
        // Backward compatibility: static if configured, otherwise DHCP
        if (hasStaticIP) {
            SerialPrint("i", "ETH", "Using STATIC IP mode (legacy)");
            ethStarted = applyStaticEthernetConfig(ethIpStr, ethGatewayStr, ethSubnetStr, ethDnsStr);
        } else {
            SerialPrint("i", "ETH", "Using DHCP for W5500 (legacy)");
            ethStarted = startEthernetDhcp(maxAttempts);
            ethDhcpFailed = !ethStarted;
        }
    }

    if (!ethStarted) {
        SerialPrint("e", "ETH", "W5500 initialization FAILED");
        ethInitialized = false;
        ethDhcpFailed = true;
        ethLastRetry = millis();
        SPI.end();
        return false;
    }

    // Check that the chip is detected as W5500
    if (Ethernet.hardwareStatus() != EthernetW5500) {
        SerialPrint("e", "ETH", "W5500 chip not detected (hardwareStatus: " + String((int)Ethernet.hardwareStatus()) + ")");
        ethInitialized = false;
        SPI.end();
        return false;
    }

    ethInitialized = true;
    ethConnected = true;
    ethStatus = ETH_GOT_IP;
    ethLastRetry = millis();
    ethIP = Ethernet.localIP().toString();

    // Save MAC
    uint8_t* macAddr = mac;
    ethMAC = "";
    for (int i = 0; i < 6; i++) {
        if (i > 0) ethMAC += ":";
        ethMAC += String(macAddr[i], HEX);
    }
    ethMAC.toUpperCase();

    SerialPrint("i", "ETH", "Got IP: " + ethIP);
    SerialPrint("i", "ETH", "MAC: " + ethMAC);

    // Save IP to settings and start MQTT if needed
    saveEthernetIPAndInitMqtt();

    SerialPrint("i", "ETH", "W5500 Ethernet initialization complete");
    return true;
}

void ethEnd() {
    if (!ethInitialized) {
        return;
    }

    SerialPrint("i", "ETH", "Deinitializing Ethernet (W5500)...");

    // ETH.end() not applicable for W5500 SPI Ethernet;
    ethConnected = false;
    ethStatus = ETH_DISCONNECTED;
    ethIP = "";
    ethMAC = "";
    ethInitialized = false;
    ethDhcpFailed = false;
    ethStaticFallback = false;
    ethLinkUp = false;

    SPI.end();
    SerialPrint("i", "ETH", "Ethernet deinitialized");
}

bool ethernetRetry() {
    if (ethInitialized && isEthernetConnected()) {
        return true;
    }

    // Avoid aggressive retries: the full W5500/DHCP setup blocks long enough
    // to make a 5-second retry interval unnecessarily aggressive.
    if (millis() - ethLastRetry < ETH_RETRY_INTERVAL_MS) {
        return false;
    }
    ethLastRetry = millis();

    if (!ethInitialized) {
        // Full reinit if we never succeeded
        return ethernetInit();
    }

    // We are initialized but lost IP or link. Try DHCP again (if enabled) or just refresh state.
    bool ethDhcp = false;
    jsonRead(settingsFlashJson, "ethDhcp", ethDhcp);
    if (ethDhcp || ethDhcpFailed) {
        SerialPrint("i", "ETH", "Retrying DHCP...");
        if (startEthernetDhcp(2)) {
            ethDhcpFailed = false;
            ethStaticFallback = false;
            ethConnected = true;
            ethStatus = ETH_GOT_IP;
            ethIP = Ethernet.localIP().toString();

            uint8_t* macAddr = mac;
            ethMAC = "";
            for (int i = 0; i < 6; i++) {
                if (i > 0) ethMAC += ":";
                ethMAC += String(macAddr[i], HEX);
            }
            ethMAC.toUpperCase();

            SerialPrint("i", "ETH", "Got IP: " + ethIP);
            SerialPrint("i", "ETH", "MAC: " + ethMAC);
            saveEthernetIPAndInitMqtt();
            return true;
        }
        return false;
    }

    // Static mode (or unknown state) lost its configuration: full re-init
    ethInitialized = false;
    return ethernetInit();
}

bool isEthernetConnected() {
    if (!ethInitialized) return false;
    // Check link status and presence of IP
    if (Ethernet.linkStatus() != LinkON) return false;
    IPAddress ip = Ethernet.localIP();
    if (ip == INADDR_NONE || ip.toString() == "0.0.0.0") return false;
    return ethConnected && ethStatus == ETH_GOT_IP;
}

String getEthernetIP() {
    if (!ethInitialized) return "";
    return Ethernet.localIP().toString();
}

String getEthernetMAC() {
    if (!ethInitialized) return "";
    uint8_t* macAddr = mac;
    String macStr = "";
    for (int i = 0; i < 6; i++) {
        if (i > 0) macStr += ":";
        macStr += String(macAddr[i], HEX);
    }
    macStr.toUpperCase();
    return macStr;
}

EthernetStatus getEthernetStatus() {
    return ethStatus;
}

void checkEthernetConnection() {
    if (!ethInitialized) {
        // If Ethernet is enabled but never initialized, periodic check may retry
        if (jsonReadBool(settingsFlashJson, "useEthernet") && ethDhcpFailed) {
            ethernetRetry();
        }
        return;
    }

    bool linkNow = (Ethernet.linkStatus() == LinkON);
    if (linkNow != ethLinkUp) {
        ethLinkUp = linkNow;
        SerialPrint(linkNow ? "i" : "e", "ETH", linkNow ? "Link up" : "Link down");
    }

    if (linkNow) {
        IPAddress currentIP = Ethernet.localIP();
        bool hasIP = (currentIP != INADDR_NONE && currentIP.toString() != "0.0.0.0");

        if (hasIP) {
            Ethernet.maintain();
            if (!ethConnected || ethIP != currentIP.toString() || ethStatus != ETH_GOT_IP) {
                ethIP = currentIP.toString();
                ethConnected = true;
                ethStatus = ETH_GOT_IP;
                SerialPrint("i", "ETH", "Got IP: " + ethIP);

                uint8_t* macAddr = mac;
                ethMAC = "";
                for (int i = 0; i < 6; i++) {
                    if (i > 0) ethMAC += ":";
                    ethMAC += String(macAddr[i], HEX);
                }
                ethMAC.toUpperCase();
                SerialPrint("i", "ETH", "MAC: " + ethMAC);

                // Save IP to settings and start MQTT if needed
                saveEthernetIPAndInitMqtt();
            }
        } else {
            // Link up but no IP yet (DHCP still pending or router rebooting)
            if (ethConnected) {
                ethConnected = false;
                ethStatus = ETH_CONNECTING;
                SerialPrint("w", "ETH", "Link up but IP lost, waiting for IP...");
            } else if (ethStatus != ETH_CONNECTING) {
                ethStatus = ETH_CONNECTING;
                SerialPrint("i", "ETH", "Ethernet connecting...");
            }

            // Retry DHCP/static config when link is up but IP is missing
            ethernetRetry();
        }
    } else {
        // Cable disconnected
        if (ethConnected) {
            SerialPrint("e", "ETH", "Link down - connection lost");
            ethConnected = false;
            ethStatus = ETH_DISCONNECTED;
            ethIP = "";
        }
    }
}

#elif defined(ESP8266)

// Stub for ESP8266
static EthernetStatus ethStatus = ETH_DISCONNECTED;
static bool ethInitialized = false;

bool ethernetInit() {
    ethInitialized = false;
    SerialPrint("w", "ETH", "Ethernet not supported on this platform");
    return false;
}

bool ethernetRetry() {
    return false;
}

void ethEnd() {
    ethInitialized = false;
    ethStatus = ETH_DISCONNECTED;
    SerialPrint("w", "ETH", "Ethernet not supported on this platform");
}

bool isEthernetConnected() {
    return false;
}

String getEthernetIP() {
    return "";
}

String getEthernetMAC() {
    return "";
}

EthernetStatus getEthernetStatus() {
    return ETH_DISCONNECTED;
}

void checkEthernetConnection() {
    // Not supported
}

// Ethernet event handler (Ethernet library does not use WiFi events)
// void onEthEvent(WiFiEvent_t event);

#endif