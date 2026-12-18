#pragma once

#include "Global.h"

#if defined(ESP32) || defined(ESP8266)

/**
 * @brief Инициализация Ethernet HTTP/WebSocket серверов.
 *
 * Вызывается из setup() только если Ethernet реально поднял IP. Сами серверы
 * начинают принимать клиентов только при активном Ethernet.
 */
void ethernetServersInit();

/**
 * @brief Остановка Ethernet HTTP/WebSocket серверов.
 *
 * Отключает клиентов и освобождает listen-сокеты. Вызывается при потере
 * Ethernet, чтобы освободить порты для WiFi-серверов.
 */
void ethernetServersStop();

/**
 * @brief Циклическая обработка Ethernet HTTP/WebSocket клиентов.
 *
 * Вызывается из loop(). Если Ethernet не активен, функция отключает клиентов.
 */
void ethernetServersLoop();

/**
 * @brief Возвращает true, если Ethernet-серверы сейчас активны.
 */
boolean ethernetServersActive();

/**
 * @brief Отправляет текстовое WebSocket-сообщение одному Ethernet-клиенту.
 */
void ethWsSendTXT(uint8_t clientNum, const String& msg);

/**
 * @brief Отправляет бинарный WebSocket-кадр одному Ethernet-клиенту.
 * @param fin true если это последний фрейм сообщения.
 * @param continuation true если это продолжение фрагментированного сообщения.
 */
void ethWsSendBIN(uint8_t clientNum, const uint8_t* data, size_t len, bool fin = true, bool continuation = false);

/**
 * @brief Отправляет текстовое сообщение всем подключённым Ethernet WS клиентам.
 */
void ethWsBroadcastTXT(const String& msg);

/**
 * @brief Отправляет бинарный кадр всем подключённым Ethernet WS клиентам.
 */
void ethWsBroadcastBIN(const uint8_t* data, size_t len);

/**
 * @brief Возвращает количество подключённых Ethernet WS клиентов.
 */
int getEthWSClients();

#endif // defined(ESP32) || defined(ESP8266)
