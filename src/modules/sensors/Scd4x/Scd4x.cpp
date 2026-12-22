/******************************************************************
   Встроенный драйвер Sensirion SCD4x (SCD40/SCD41)
   для IoTManager v4. Работает поверх глобальной шины Arduino Wire.

   Протокол SCD4x (Interface Description SCD40/SCD41):
    - I2C-адрес: 0x62;
    - Команды: 16-битные коды, передаются без регистрового байта;
    - После записи команды нужна пауза ~1 мс перед чтением ответа;
    - Каждое 16-битное слово данных защищено CRC-8 (poly 0x31, init 0xFF).

   Адаптировано на основе adapter_scd4x из HOMEd/SensorHub.
 ******************************************************************/

#include "Global.h"
#include "classes/IoTItem.h"

#include "Wire.h"
#include <map>

/* ==========================================================================
 * Мини-драйвер SCD4x
 * ======================================================================== */
class Scd4xDriver {
public:
    explicit Scd4xDriver(uint8_t address = 0x62)
        : _addr(address), _online(false), _initialized(false),
          _lastRetryMs(0), _lastReadMs(0), _lastStatusLogMs(0), _hasSample(false),
          _co2(0), _temperature(0.0f), _humidity(0.0f) {}

    bool begin() {
        _lastRetryMs = millis();
        _initialized = false;
        _online = false;
        _hasSample = false;
        _lastStatusLogMs = 0;
        if (!ensureI2C()) return false;
        Wire.beginTransmission(_addr);
        if (Wire.endTransmission() != 0) {
            SerialPrint("e", "SCD4x", "Device not found at 0x" + uint64ToStringIoTM(_addr, 16));
            _online = false;
            return false;
        }

        /* Датчик мог остаться в периодическом режиме — останавливаем.
           Datasheet: stop-to-idle — до 500 мс. */
        writeCommand(SCD4X_CMD_STOP);
        delay(500);

        /* Проверка связи + серийный номер */
        uint16_t ser[3];
        if (!readWords(SCD4X_CMD_GET_SERIAL, 3, ser, 1)) {
            /* После программной перезагрузки/OTA датчик часто ещё выходит из
               периодического режима — даём ему оставшиеся время и пробуем снова. */
            delay(480);
            if (!readWords(SCD4X_CMD_GET_SERIAL, 3, ser, 1)) {
                SerialPrint("e", "SCD4x", "No response at 0x" + uint64ToStringIoTM(_addr, 16));
                _online = false;
                return false;
            }
        }

        SerialPrint("i", "SCD4x", "Found at 0x" + uint64ToStringIoTM(_addr, 16) +
                                  ", SN " + uint64ToStringIoTM(ser[0], 16) +
                                  uint64ToStringIoTM(ser[1], 16) +
                                  uint64ToStringIoTM(ser[2], 16));

        /* Старт периодического измерения; первый готовый образец — через ~5 с */
        if (!writeCommand(SCD4X_CMD_START_PERIODIC)) {
            SerialPrint("e", "SCD4x", "Failed to start periodic measurement");
            _online = false;
            return false;
        }
        delayMicroseconds(1000);

        _online = true;
        _initialized = true;
        _lastRetryMs = millis();
        return true;
    }


    /* Один образец используется всеми элементами датчика. */
    bool readAll() {
        if (!_initialized) {
            if (millis() - _lastRetryMs >= 5000) begin();
            return false;
        }

        /* Если все элементы опрашивают датчик одновременно, не гоняем шину лишний раз */
        if (_hasSample && (millis() - _lastReadMs) < 200) {
            return _online;
        }

        /* Проверяем готовность нового образца */
        uint16_t ready;
        if (!readWords(SCD4X_CMD_GET_DATA_READY, 1, &ready, 1)) {
            _online = false;
            _hasSample = false;
            tryRecover();
            return false;
        }
        if ((ready & 0x07FF) == 0) {
            _online = true;
            unsigned long now = millis();
            bool noRecentSample = !_hasSample || now - _lastReadMs >= 15000;
            if (noRecentSample && now - _lastStatusLogMs >= 5000) {
                _lastStatusLogMs = now;
                SerialPrint("w", "SCD4x", "Waiting for measurement, data-ready=0x" +
                                             uint64ToStringIoTM(ready, 16));
            }
            return _hasSample && (millis() - _lastReadMs) < 5000;
        }

        /* Читаем измерение */
        uint16_t m[3];
        if (!readWords(SCD4X_CMD_READ_MEASUREMENT, 3, m, 3)) {
            _online = false;
            _hasSample = false;
            tryRecover();
            return false;
        }

        if (m[0] == 0) {
            SerialPrint("e", "SCD4x", "Invalid measurement: CO2 is zero");
            _hasSample = false;
            return false;
        }

        _co2 = (float)m[0];
        _temperature = -45.0f + 175.0f * (float)m[1] / 65535.0f;
        _humidity = 100.0f * (float)m[2] / 65535.0f;
        if (_humidity < 0.0f) _humidity = 0.0f;
        if (_humidity > 100.0f) _humidity = 100.0f;

        _online = true;
        _lastReadMs = millis();
        _hasSample = true;
        _lastStatusLogMs = 0;
        SerialPrint("i", "SCD4x", "Measurement CO2=" + String(_co2, 0) +
                                     " ppm, T=" + String(_temperature, 1) +
                                     " C, RH=" + String(_humidity, 1) + "%");
        return true;
    }

    bool isOnline() const { return _online; }

    float getCo2() const { return _co2; }
    float getTemperature() const { return _temperature; }
    float getHumidity() const { return _humidity; }

private:
    enum {
        SCD4X_CMD_START_PERIODIC   = 0x21B1,
        SCD4X_CMD_STOP             = 0x3F86,
        SCD4X_CMD_READ_MEASUREMENT = 0xEC05,
        SCD4X_CMD_GET_DATA_READY   = 0xE4B8,
        SCD4X_CMD_GET_SERIAL       = 0x3682,
    };

    static constexpr size_t SCD4X_MAX_WORDS = 9;

    uint8_t _addr;
    bool _online;
    bool _initialized;
    unsigned long _lastRetryMs;
    unsigned long _lastReadMs;
    unsigned long _lastStatusLogMs;
    bool _hasSample;

    float _co2;
    float _temperature;
    float _humidity;

    bool writeCommand(uint16_t cmd) {
        Wire.beginTransmission(_addr);
        Wire.write((uint8_t)(cmd >> 8));
        Wire.write((uint8_t)cmd);
        return Wire.endTransmission() == 0;
    }

    bool readWords(uint16_t cmd, size_t n, uint16_t *words, uint32_t delayMs) {
        if (n == 0 || n > SCD4X_MAX_WORDS || !words) return false;

        if (!writeCommand(cmd)) {
            SerialPrint("e", "SCD4x", "Failed to write command 0x" + uint64ToStringIoTM(cmd, 16));
            return false;
        }
        if (delayMs) delay(delayMs);
        else delayMicroseconds(1000);

        uint8_t got = Wire.requestFrom((int)_addr, (int)(n * 3));
        if (got != n * 3) {
            SerialPrint("e", "SCD4x", "Read timeout, got " + String(got) + " of " + String(n * 3) + " bytes");
            return false;
        }

        uint8_t buf[SCD4X_MAX_WORDS * 3];
        for (size_t i = 0; i < n * 3; i++) buf[i] = (uint8_t)Wire.read();

        for (size_t i = 0; i < n; i++) {
            const uint8_t *w = buf + i * 3;
            if (calcCrc8(w, 2) != w[2]) {
                SerialPrint("e", "SCD4x", "CRC mismatch word " + String(i + 1) + "/" + String(n));
                return false;
            }
            words[i] = (uint16_t)(w[0] << 8 | w[1]);
        }
        return true;
    }

    void tryRecover() {
        unsigned long now = millis();
        if ((now - _lastRetryMs) < 5000) return;
        _lastRetryMs = now;

        SerialPrint("w", "SCD4x", "Recovering connection at 0x" + uint64ToStringIoTM(_addr, 16));
        begin();
    }

    static uint8_t calcCrc8(const uint8_t *data, size_t len) {
        uint8_t crc = 0xFF;
        for (size_t i = 0; i < len; i++) {
            crc ^= data[i];
            for (int b = 0; b < 8; b++) {
                crc = (crc & 0x80) ? (uint8_t)((crc << 1) ^ 0x31) : (uint8_t)(crc << 1);
            }
        }
        return crc;
    }
};

/* ==========================================================================
 * Глобальная карта драйверов по адресу
 * ======================================================================== */
std::map<uint8_t, Scd4xDriver*> scd4xSensors;

/* ==========================================================================
 * Классы элементов IoTManager
 * ======================================================================== */
class Scd4xco2 : public IoTItem {
private:
    Scd4xDriver *_scd = nullptr;

public:
    Scd4xco2(Scd4xDriver *scd, String parameters) : IoTItem(parameters) {
        _scd = scd;
    }

    void doByInterval() {
        if (_scd && _scd->readAll()) {
            value.isDecimal = true;
            regEvent(_scd->getCo2(), "Scd4xco2");
        } else if (_scd && !isValueSet()) {
            suspendNextDoByInt(1000);
        }
    }

    ~Scd4xco2() {}
};

class Scd4xt : public IoTItem {
private:
    Scd4xDriver *_scd = nullptr;

public:
    Scd4xt(Scd4xDriver *scd, String parameters) : IoTItem(parameters) {
        _scd = scd;
    }

    void doByInterval() {
        if (_scd && _scd->readAll()) {
            value.isDecimal = true;
            regEvent(_scd->getTemperature(), "Scd4xt");
        } else if (_scd && !isValueSet()) {
            suspendNextDoByInt(1000);
        }
    }

    ~Scd4xt() {}
};

class Scd4xh : public IoTItem {
private:
    Scd4xDriver *_scd = nullptr;

public:
    Scd4xh(Scd4xDriver *scd, String parameters) : IoTItem(parameters) {
        _scd = scd;
    }

    void doByInterval() {
        if (_scd && _scd->readAll()) {
            value.isDecimal = true;
            regEvent(_scd->getHumidity(), "Scd4xh");
        } else if (_scd && !isValueSet()) {
            suspendNextDoByInt(1000);
        }
    }

    ~Scd4xh() {}
};

/* ==========================================================================
 * Точка входа API модуля
 * ======================================================================== */
void* getAPI_Scd4x(String subtype, String param) {
    if (subtype == F("Scd4xco2") || subtype == F("Scd4xt") || subtype == F("Scd4xh")) {
        String sAddr;
        jsonRead(param, "addr", sAddr);
        if (sAddr == "") {
            scanI2C();
            return nullptr;
        }

        char *end;
        long parsedAddr = strtol(sAddr.c_str(), &end, 0);
        if (*end != '\0' || parsedAddr != 0x62) {
            SerialPrint("e", "SCD4x", "Invalid address: " + sAddr);
            return nullptr;
        }
        uint8_t addr = static_cast<uint8_t>(parsedAddr);
        if (scd4xSensors.find(addr) == scd4xSensors.end()) {
            Scd4xDriver *scd = new Scd4xDriver(addr);
            if (!scd) {
                SerialPrint("e", "SCD4x", "Init failed at 0x" + sAddr);
                return nullptr;
            }
            scd->begin();
            scd4xSensors[addr] = scd;
        }

        if (subtype == F("Scd4xco2")) {
            return new Scd4xco2(scd4xSensors[addr], param);
        } else if (subtype == F("Scd4xt")) {
            return new Scd4xt(scd4xSensors[addr], param);
        } else if (subtype == F("Scd4xh")) {
            return new Scd4xh(scd4xSensors[addr], param);
        }
    }

    return nullptr;
}

