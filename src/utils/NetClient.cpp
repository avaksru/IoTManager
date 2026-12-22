#include "utils/NetClient.h"

#if defined(ESP32) || defined(ESP8266)

#include "utils/SerialPrint.h"
#include "utils/EthernetUtils.h"

NetClient::NetClient() = default;

NetClient::~NetClient() {
    stop();
}

Client* NetClient::selectClient(const char* host, uint16_t port) {
    // Если уже выбран клиент и соединение активно — не переключаемся посередине,
    // чтобы не потерять установленный TCP-сокет. Перевыбор произойдёт при
    // следующем connect() после disconnect/stop().
    if (activeClient != nullptr && activeClient->connected()) {
        return activeClient;
    }

    // useWiFi == 0 -> не учитываем WiFi как активный интерфейс, даже если
    // радиомодуль по какой-то причине сообщает WL_CONNECTED.
    bool useWiFi = jsonReadBool(settingsFlashJson, "useWiFi");
    bool wifiUp = useWiFi && (WiFi.status() == WL_CONNECTED);
#ifdef NETCLIENT_ETHERNET_SUPPORTED
    bool ethUp = isEthernetConnected();
    String pref;
    // Читаем предпочтительный интерфейс из настроек (wifi/eth/auto).
    // Для совместимости значение по умолчанию — "auto".
    if (!jsonRead(settingsFlashJson, F("prefInterface"), pref)) {
        pref = F("auto");
    }
    pref.toLowerCase();
#endif

    Client* chosen = nullptr;
    bool chooseEth = false;

#ifdef NETCLIENT_ETHERNET_SUPPORTED
    // useWiFi == 0 полностью исключает WiFi из выбора.
    if (!useWiFi && ethUp) {
        chosen = &ethClient;
        chooseEth = true;
    } else if (pref == F("eth") || pref == F("ethernet")) {
        if (ethUp) {
            chosen = &ethClient;
            chooseEth = true;
        } else if (wifiUp) {
            chosen = &wifiClient;
            chooseEth = false;
        }
    } else if (pref == F("wifi")) {
        if (wifiUp) {
            chosen = &wifiClient;
            chooseEth = false;
        } else if (ethUp) {
            chosen = &ethClient;
            chooseEth = true;
        }
    } else {
        // auto: предпочитаем WiFi, если он есть, иначе Ethernet
        if (wifiUp) {
            chosen = &wifiClient;
            chooseEth = false;
        } else if (ethUp) {
            chosen = &ethClient;
            chooseEth = true;
        }
    }
#else
    if (wifiUp) {
        chosen = &wifiClient;
    }
#endif

    if (chosen == nullptr) {
        SerialPrint("E", F("NET"), F("No active network interface available"));
        return nullptr;
    }

    // Если ранее использовался другой клиент — остановим его, чтобы не течь сокеты.
    if (activeClient != nullptr && activeClient != chosen && activeClient->connected()) {
        activeClient->stop();
    }

    activeClient = chosen;
    usingEth = chooseEth;

    if (host != nullptr) {
        String iface = usingEth ? F("Ethernet") : F("WiFi");
        SerialPrint("i", F("NET"), "MQTT via " + iface + " to " + host + ":" + String(port));
    }

    return activeClient;
}

int NetClient::connect(IPAddress ip, uint16_t port) {
    Client* client = selectClient("IP", port);
    if (client == nullptr) {
        return 0;
    }
    return client->connect(ip, port);
}

int NetClient::connect(const char* host, uint16_t port) {
    Client* client = selectClient(host, port);
    if (client == nullptr) {
        return 0;
    }
    return client->connect(host, port);
}

size_t NetClient::write(uint8_t data) {
    if (activeClient == nullptr) return 0;
    return activeClient->write(data);
}

size_t NetClient::write(const uint8_t* buf, size_t size) {
    if (activeClient == nullptr) return 0;
    return activeClient->write(buf, size);
}

int NetClient::available() {
    if (activeClient == nullptr) return 0;
    return activeClient->available();
}

int NetClient::read() {
    if (activeClient == nullptr) return -1;
    return activeClient->read();
}

int NetClient::read(uint8_t* buf, size_t size) {
    if (activeClient == nullptr) return 0;
    return activeClient->read(buf, size);
}

int NetClient::peek() {
    if (activeClient == nullptr) return -1;
    return activeClient->peek();
}

void NetClient::flush() {
    if (activeClient == nullptr) return;
    activeClient->flush();
}

void NetClient::stop() {
    if (activeClient != nullptr) {
        activeClient->stop();
    }
    activeClient = nullptr;
    usingEth = false;
}

uint8_t NetClient::connected() {
    if (activeClient == nullptr) return 0;
    return activeClient->connected();
}

NetClient::operator bool() {
    if (activeClient == nullptr) return false;
    return static_cast<bool>(*activeClient);
}

String NetClient::getActiveInterface() const {
    return usingEth ? F("Ethernet") : F("WiFi");
}

#endif // defined(ESP32) || defined(ESP8266)
