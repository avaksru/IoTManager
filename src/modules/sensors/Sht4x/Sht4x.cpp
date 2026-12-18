/******************************************************************
  Встроенный драйвер Sensirion SHT4x (SHT40/SHT41/SHT43)
  для IoTManager v4. Работает поверх глобальной шины Arduino Wire.

  Протокол SHT4x:
   - I2C-адрес: 0x44 (варианты датчика могут использовать 0x45/0x46);
   - Команды: 1 байт, передаются без регистрового байта;
   - Single-shot замер высокой точности: 0xFD, пауза ~10 мс,
     чтение 6 байт [T_hi, T_lo, CRC, RH_hi, RH_lo, CRC];
   - CRC-8 Sensirion: poly 0x31, init 0xFF.

  Адаптировано на основе adapter_sht4x из HOMEd/SensorHub.
 ******************************************************************/

#include "Global.h"
#include "classes/IoTItem.h"

#include "Wire.h"
#include <map>

/* ==========================================================================
 * Мини-драйвер SHT4x
 * ======================================================================== */
class Sht4xDriver {
public:
    explicit Sht4xDriver(uint8_t address = 0x44) : _addr(address), _online(false), _lastRetryMs(0) {}

    bool begin() {
        _lastRetryMs = millis();
        _online = false;
        if (!ensureI2C()) return false;
        Wire.beginTransmission(_addr);
        if (Wire.endTransmission() != 0) {
            SerialPrint("e", "SHT4x", "Device not found at 0x" + uint64ToStringIoTM(_addr, 16));
            return false;
        }

        /* Проверка связи: читаем серийный номер (32 бита, 2 слова с CRC) */
        if (!writeCommand(SHT4X_CMD_SERIAL)) {
            SerialPrint("e", "SHT4x", "Failed to request serial number");
            return false;
        }
        delay(15);
        uint8_t buf[6];
        if (Wire.requestFrom((int)_addr, 6) != 6) {
            SerialPrint("e", "SHT4x", "Failed to read serial number");
            return false;
        }
        for (int i = 0; i < 6; i++) buf[i] = (uint8_t)Wire.read();
        if (!checkCrc(buf, 0, 6)) {
            SerialPrint("e", "SHT4x", "Serial number CRC mismatch");
            return false;
        }

        uint16_t snHi = (uint16_t)(buf[0] << 8 | buf[1]);
        uint16_t snLo = (uint16_t)(buf[3] << 8 | buf[4]);
        SerialPrint("i", "SHT4x", "Found at 0x" + uint64ToStringIoTM(_addr, 16) +
                                  ", SN " + uint64ToStringIoTM(snHi, 16) +
                                  uint64ToStringIoTM(snLo, 16));

        /* Программный сброс на всякий случай */
        if (!softReset()) {
            SerialPrint("e", "SHT4x", "Reset failed");
            return false;
        }
        _online = true;
        return true;
    }

    bool read(float &temperature, float &humidity) {
        if (!_online && (millis() - _lastRetryMs < 5000 || !begin())) return false;

        if (!writeCommand(SHT4X_CMD_MEAS_HIGH)) {
            SerialPrint("e", "SHT4x", "Failed to start measurement");
            _online = false;
            _lastRetryMs = millis();
            return false;
        }
        delay(15);  // datasheet: до 10 мс на высокую точность

        uint8_t buf[6];
        uint8_t got = Wire.requestFrom((int)_addr, 6);
        if (got != 6) {
            SerialPrint("e", "SHT4x", "Read timeout, got " + String(got) + " bytes");
            _online = false;
            _lastRetryMs = millis();
            return false;
        }
        for (int i = 0; i < 6; i++) buf[i] = (uint8_t)Wire.read();

        if (!checkCrc(buf, 0, 6)) {
            SerialPrint("e", "SHT4x", "CRC mismatch");
            return false;
        }

        uint16_t tRaw = (uint16_t)(buf[0] << 8 | buf[1]);
        uint16_t hRaw = (uint16_t)(buf[3] << 8 | buf[4]);

        temperature = -45.0f + 175.0f * (float)tRaw / 65535.0f;
        humidity    = -6.0f  + 125.0f * (float)hRaw / 65535.0f;
        if (humidity < 0.0f)   humidity = 0.0f;
        if (humidity > 100.0f) humidity = 100.0f;

        return true;
    }

    bool isOnline() const { return _online; }

private:
    static constexpr uint8_t SHT4X_CMD_MEAS_HIGH    = 0xFD;
    static constexpr uint8_t SHT4X_CMD_SERIAL       = 0x89;
    static constexpr uint8_t SHT4X_CMD_SOFT_RESET   = 0x94;

    uint8_t _addr;
    bool _online;
    unsigned long _lastRetryMs;

    bool writeCommand(uint8_t cmd) {
        Wire.beginTransmission(_addr);
        Wire.write(cmd);
        return Wire.endTransmission() == 0;
    }

    bool softReset() {
        if (!writeCommand(SHT4X_CMD_SOFT_RESET)) return false;
        delay(2);
        return true;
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

    static bool checkCrc(const uint8_t *buf, size_t wordOffset, size_t totalBytes) {
        for (size_t i = wordOffset; i < totalBytes; i += 3) {
            if (i + 2 >= totalBytes) return false;
            if (calcCrc8(&buf[i], 2) != buf[i + 2]) return false;
        }
        return true;
    }
};

/* ==========================================================================
 * Глобальная карта драйверов по адресу (если несколько датчиков на шине)
 * ======================================================================== */
std::map<uint8_t, Sht4xDriver*> sht4xSensors;

/* ==========================================================================
 * Классы элементов IoTManager
 * ======================================================================== */
class Sht4xt : public IoTItem {
private:
    Sht4xDriver *_sht = nullptr;

public:
    Sht4xt(Sht4xDriver *sht, String parameters) : IoTItem(parameters) {
        _sht = sht;
    }

    void doByInterval() {
        float t, h;
        if (_sht && _sht->read(t, h)) {
            value.isDecimal = true;
            regEvent(t, "Sht4xt");
        } else {
            SerialPrint("e", "Sensor Sht4xt", "Error", String(_id.c_str()));
        }
    }

    ~Sht4xt() {}
};

class Sht4xh : public IoTItem {
private:
    Sht4xDriver *_sht = nullptr;

public:
    Sht4xh(Sht4xDriver *sht, String parameters) : IoTItem(parameters) {
        _sht = sht;
    }

    void doByInterval() {
        float t, h;
        if (_sht && _sht->read(t, h)) {
            value.isDecimal = true;
            regEvent(h, "Sht4xh");
        } else {
            SerialPrint("e", "Sensor Sht4xh", "Error", String(_id.c_str()));
        }
    }

    ~Sht4xh() {}
};

/* ==========================================================================
 * Точка входа API модуля
 * ======================================================================== */
void* getAPI_Sht4x(String subtype, String param) {
    if (subtype == F("Sht4xt") || subtype == F("Sht4xh")) {
        String sAddr;
        jsonRead(param, "addr", sAddr);
        if (sAddr == "") {
            scanI2C();
            return nullptr;
        }

        char *end;
        long parsedAddr = strtol(sAddr.c_str(), &end, 0);
        if (*end != '\0' || parsedAddr < 0x08 || parsedAddr > 0x77) {
            SerialPrint("e", "SHT4x", "Invalid address: " + sAddr);
            return nullptr;
        }
        uint8_t addr = static_cast<uint8_t>(parsedAddr);
        if (sht4xSensors.find(addr) == sht4xSensors.end()) {
            Sht4xDriver *sht = new Sht4xDriver(addr);
            if (!sht) {
                SerialPrint("e", "SHT4x", "Init failed at 0x" + sAddr);
                return nullptr;
            }
            sht->begin();
            sht4xSensors[addr] = sht;
        }

        if (subtype == F("Sht4xt")) {
            return new Sht4xt(sht4xSensors[addr], param);
        } else if (subtype == F("Sht4xh")) {
            return new Sht4xh(sht4xSensors[addr], param);
        }
    }

    return nullptr;
}

