#pragma once

#include <Arduino.h>
#include <Client.h>

// NetClient реализован для ESP32 (кроме S3) и ESP8266, где есть оба стека:
// WiFiClient и EthernetClient (W5500). На ESP32-S3 и LibreTiny Ethernet не
// поддерживается, поэтому там сохраняется прямое использование WiFiClient.
#if defined(ESP32) || defined(ESP8266)
#include <WiFiClient.h>

#if !defined(ESP32S3) && !defined(CONFIG_IDF_TARGET_ESP32S3)
#include <Ethernet.h>
#define NETCLIENT_ETHERNET_SUPPORTED
#endif

/**
 * @brief Универсальный TCP-клиент, автоматически выбирающий активный сетевой интерфейс.
 *
 * Порядок выбора интерфейса:
 * 1. Если WiFi подключен (WL_CONNECTED) и нет запрета — используется WiFiClient.
 * 2. Иначе, если Ethernet подключен — используется EthernetClient.
 * 3. Иначе соединение не устанавливается.
 *
 * После выбора интерфейса на всё время TCP-соединения используется один и тот
 * же физический клиент. При разрыве MQTT-переподключение выберет актуальный
 * интерфейс заново.
 */
class NetClient : public Client {
public:
    NetClient();
    ~NetClient();

    int connect(IPAddress ip, uint16_t port) override;
    int connect(const char* host, uint16_t port) override;
    size_t write(uint8_t data) override;
    size_t write(const uint8_t* buf, size_t size) override;
    int available() override;
    int read() override;
    int read(uint8_t* buf, size_t size) override;
    int peek() override;
    void flush() override;
    void stop() override;
    uint8_t connected() override;
    operator bool() override;

    /// Возвращает true, если в данный момент используется EthernetClient.
    bool isEthernetActive() const { return usingEth; }

    /// Возвращает имя активного интерфейса для диагностики.
    String getActiveInterface() const;

private:
    WiFiClient wifiClient;
#ifdef NETCLIENT_ETHERNET_SUPPORTED
    EthernetClient ethClient;
#endif
    Client* activeClient = nullptr;
    bool usingEth = false;

    /**
     * @brief Выбирает активный клиент в зависимости от состояния сети.
     * @param host хост (используется только для логов; DNS разрешается выбранным клиентом).
     * @param port порт (только для логов).
     * @return указатель на выбранный Client или nullptr, если нет активного интерфейса.
     */
    Client* selectClient(const char* host = nullptr, uint16_t port = 0);
};
#endif // defined(ESP32) || defined(ESP8266)
