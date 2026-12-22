#ifndef LIBRETINY
#include <Wire.h>
#include "utils/SerialPrint.h"

void scanI2C() {
    if (!ensureI2C()) return;

    byte error, address;
    int nDevices;
    String message = "";
 
    nDevices = 0;
    for(address = 8; address < 127; address++ ) {
        Wire.beginTransmission(address);
        error = Wire.endTransmission();
 
        if (error == 0){
            message += "I2C device found at address 0x";
            message += uint64ToStringIoTM(address, 16);
            message += " !";
 
            nDevices++;
        }
        else if (error==4) {
            message += "Unknow error at address 0x";
            message += uint64ToStringIoTM(address, 16);
        } 
    }
    if (nDevices == 0)
        message += "No I2C devices found\n";
    else
        message += "done\n";

    SerialPrint("i", "I2C Scaner", message);
}

static bool _i2cInitialized = false;

bool ensureI2C() {
    if (_i2cInitialized) return true;

    int pinSCL = SCL, pinSDA = SDA, i2cFreq = 100000;
    if (jsonReadBool(settingsFlashJson, "i2c")) {
        if (!jsonRead(settingsFlashJson, "pinSCL", pinSCL, false) ||
            !jsonRead(settingsFlashJson, "pinSDA", pinSDA, false) ||
            !jsonRead(settingsFlashJson, "i2cFreq", i2cFreq, false) ||
            i2cFreq <= 0) {
            SerialPrint("e", "I2C", "Invalid I2C pin or frequency settings");
            return false;
        }
    }

#ifdef ESP32
    if (!Wire.begin(pinSDA, pinSCL, (uint32_t)i2cFreq)) {
        SerialPrint("e", "I2C", "Failed to initialize I2C");
        return false;
    }
#elif defined(ESP8266)
    Wire.begin(pinSDA, pinSCL);
    Wire.setClock(i2cFreq);
#else
    Wire.begin();
#endif

    _i2cInitialized = true;
    SerialPrint("i", "I2C", "Requested SDA=" + String(pinSDA) +
                                ", SCL=" + String(pinSCL) +
                                ", frequency=" + String(i2cFreq) + " Hz");
    return true;
}
#endif