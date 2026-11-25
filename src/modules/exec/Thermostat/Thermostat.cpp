#include "Global.h"
#include "classes/IoTItem.h"
#include "GyverPID.h"
#include "MqttClient.h"

extern IoTGpio IoTgpio;

class ThermostatGIST : public IoTItem
{
private:
    String _set_id;         // заданная температура
    String _term_id;        // термометр
    String _term_rezerv_id; // резервный термометр
    String _rele;           // реле
    float pv_last = 0;      // предыдущая температура
    float _gist = 1;        // гистерис
    float sp, pv, pv2;
    String interim;
    int enable = 1;
    int _direction = 0;

public:
    ThermostatGIST(String parameters) : IoTItem(parameters)
    {
        jsonRead(parameters, "set_id", _set_id);
        jsonRead(parameters, "term_id", _term_id);
        jsonRead(parameters, "term_rezerv_id", _term_rezerv_id);
        jsonRead(parameters, "gist", _gist);
        jsonRead(parameters, "rele", _rele);
        jsonRead(parameters, "direction", _direction);
    }

    void doByInterval()
    {
        // заданная температура
        IoTItem *tmp = findIoTItem(_set_id);
        if (tmp)
        {
            interim = tmp->getValue();
            sp = ::atof(interim.c_str());
        }
        // термометр
        tmp = findIoTItem(_term_id);
        if (tmp)
        {
            interim = tmp->getValue();
            pv = ::atof(interim.c_str());
        }
        if (sp && _rele != "")
        {
            if (pv > -40 && pv < 120 && pv)
            {
                if (enable)
                {
                    setValue("штатный режим");
                }
                // работаем по основному датчику
                if (pv >= sp + _gist - 0.0001 && enable)
                {
                    // SerialPrint("i", F("ThermostatPID"), "temp: " + String(pv) + " >= setpoint: " + String(sp + _gist));
                    tmp = findIoTItem(_rele);
                    if (tmp)
                    {
                        if (_direction)
                        {
                            tmp->setValue("0", true);
                        }
                        else
                        {
                            tmp->setValue("1", true);
                        }
                    }
                }
                if (pv <= sp - _gist + 0.0001 && enable)
                {
                    // SerialPrint("i", F("ThermostatPID"), "temp: " + String(pv) + " <= setpoint: " + String(sp - _gist));
                    tmp = findIoTItem(_rele);
                    if (tmp)
                    {
                        if (_direction)
                        {
                            tmp->setValue("1", true);
                        }
                        else
                        {
                            tmp->setValue("0", true);
                        }
                    }
                }
            }
            else
            {
                // резервный термометр
                if (_term_rezerv_id != "")
                {
                    tmp = findIoTItem(_term_rezerv_id);
                    if (tmp)
                    {
                        interim = tmp->getValue();
                        pv2 = ::atof(interim.c_str());
                    }
                    // работаем по резервному датчику
                    if (pv2 > -40 && pv2 < 120 && pv2)
                    {
                        if (enable)
                        {
                            setValue("резервный датчик");
                        }
                        if (pv2 >= sp + _gist - 0.0001 && enable)
                        {
                            tmp = findIoTItem(_rele);
                            if (tmp)
                            {
                                if (_direction)
                                {
                                    tmp->setValue("0", true);
                                }
                                else
                                {
                                    tmp->setValue("1", true);
                                }
                            }
                        }
                        if (pv2 <= sp - _gist + 0.0001 && enable)
                        {
                            tmp = findIoTItem(_rele);
                            if (tmp)
                            {
                                if (_direction)
                                {
                                    tmp->setValue("1", true);
                                }
                                else
                                {
                                    tmp->setValue("0", true);
                                }
                            }
                        }
                    }
                    else
                    {
                        if (enable)
                        {
                            setValue("ошибка резервного датчика");
                        }
                    }
                }
                else
                {
                    if (enable)
                    {
                        setValue("ошибка датчика температуры");
                    }
                }
            }
        }
        else
        {
            // если не заполнены настройки термостата
            setValue("ошибка настройки термостата");
        }

        pv_last = pv;
    }

    IoTValue execute(String command, std::vector<IoTValue> &param)
    {
        if (param.size() == 1)
        {
            if (command == "enable")
            {
                if (param.size())
                {
                    enable = param[0].valD;
                    if (enable)
                    {
                        setValue("включен");
                    }
                    else
                    {
                        setValue("выключен");
                    }
                }
            }
            if (command == "setDirection")
            {
                if (param.size())
                {
                    _direction = param[0].valD;
                }
            }
        }
        return {};
    }

    ~ThermostatGIST() {};
};

GyverPID *regulator = nullptr;
GyverPID *instanceregulator(float _KP, float _KI, float _KD, int interval, boolean setDirection, int setLimitsMIN, int setLimitsMAX)
{
    if (!regulator)
    {                                                      // Если библиотека ранее инициализировалась, то просто вернем указатель
                                                           // Инициализируем библиотеку
        regulator = new GyverPID(_KP, _KI, _KD, interval); // коэф. П, коэф. И, коэф. Д, период дискретизации dt (с)
        regulator->setDirection(setDirection);             // направление регулирования (NORMAL/REVERSE). ПО УМОЛЧАНИЮ СТОИТ NORMAL
        regulator->setLimits(setLimitsMIN, setLimitsMAX);  // пределы. ПО УМОЛЧАНИЮ СТОЯТ 0 И 100
        SerialPrint("i", F("ThermostatPID"), " _KP:" + String(_KP) + " _KI:" + String(_KI) + " _KD:" + String(_KD) + " interval:" + String(interval) + " _setLimitsMIN:" + String(setLimitsMIN) + " _setLimitsMAX:" + String(setLimitsMAX) + " Direction:" + String(setDirection));
        // GyverPID regulator(_KP, _KI, _KD, interval);
    }
    return regulator;
}

class ThermostatPID : public IoTItem
{
private:
    String _set_id;  // заданная температура
    String _term_id; // термометр
    boolean _setDirection;

    float _int, _KP, _KI, _KD,
        sp, pv,
        pv_last = 0, // предыдущая температура
        ierr = 0,    // интегральная погрешность
        dt = 0;      // время между измерениями
    String _rele;    // реле
    String interim;
    int enable = 1;
    int interval, _setLimitsMIN, _setLimitsMAX;
    IoTItem *tmp;
    int releState = 0;

public:
    ThermostatPID(String parameters) : IoTItem(parameters)
    {
        jsonRead(parameters, "set_id", _set_id);
        jsonRead(parameters, "term_id", _term_id);
        jsonRead(parameters, "int", _int);
        jsonRead(parameters, "KP", _KP);
        jsonRead(parameters, "KI", _KI);
        jsonRead(parameters, "KD", _KD);
        jsonRead(parameters, F("int"), interval);
        jsonRead(parameters, "rele", _rele);

        // GyverPID
        jsonRead(parameters, "setDirection", _setDirection);
        jsonRead(parameters, "setLimitsMIN", _setLimitsMIN);
        jsonRead(parameters, "setLimitsMAX", _setLimitsMAX);

       
    }

protected:
   
    void
    doByInterval()
    {
        // заданная температура
        IoTItem *tmp = findIoTItem(_set_id);
        if (tmp)
        {
            interim = tmp->getValue();
            sp = ::atof(interim.c_str());
        }
        // термометр
        tmp = findIoTItem(_term_id);
        if (tmp)
        {
            interim = tmp->getValue();
            pv = ::atof(interim.c_str());
        }
        if (enable)
        {
          
            instanceregulator(_KP, _KI, _KD, interval, _setDirection, _setLimitsMIN, _setLimitsMAX)->setpoint = sp;
            instanceregulator(_KP, _KI, _KD, interval, _setDirection, _setLimitsMIN, _setLimitsMAX)->input = pv;
            value.valD = instanceregulator(_KP, _KI, _KD, interval, _setDirection, _setLimitsMIN, _setLimitsMAX)->getResult();
            SerialPrint("i", F("ThermostatPID"), " _KP:" + String(_KP) + " _KI:" + String(_KI) + " _KD:" + String(_KD) + " interval:" + String(interval) + " _setLimitsMIN:" + String(_setLimitsMIN) + " _setLimitsMAX:" + String(_setLimitsMAX) + " Direction:" + String(_setDirection));
            SerialPrint("i", F("ThermostatPID"), "setpoint: " + String(sp) + " input: " + String(pv));
            regEvent(value.valD, "ThermostatPID", false, true);
        }
        else
        {
            value.valD = 0;
            regEvent(value.valD, "ThermostatPID", false, true);
        }
        pv_last = pv;
    }

    // временное решение
    unsigned long currentMillis;
    unsigned long prevMillis;
    unsigned long difference;

    void loop()
    {
        if (enableDoByInt)
        {
            currentMillis = millis();
            difference = currentMillis - prevMillis;

            if (_rele != "" && enable && value.valD * interval / 100 > difference / 1000 && releState == 0)
            {
                releState = 1;
                tmp = findIoTItem(_rele);
                if (tmp)
                    tmp->setValue("1", true);
            }
            if (_rele != "" && enable && value.valD * interval / 100 < difference / 1000 && releState == 1)
            {
                releState = 0;
                tmp = findIoTItem(_rele);
                if (tmp)
                    tmp->setValue("0", true);
            }

            if (difference >= interval * 1000)
            {
                prevMillis = millis();
                this->doByInterval();
            }
        }
    }
    IoTValue execute(String command, std::vector<IoTValue> &param)
    {
        if (param.size() == 1)
        {
            if (command == "enable")
            {
                if (param.size())
                {
                    enable = param[0].valD;
                    if (enable == 0)
                    {
                        delete regulator;
                        regulator = nullptr;
                        //    instanceregulator(_KP, _KI, _KD, interval, _setDirection, _setLimitsMIN, _setLimitsMAX);
                    }
                }
            }
            if (command == "setLimitsMIN")
            {
                if (param.size())
                {
                    _setLimitsMIN = param[0].valD;
                    if (regulator)
                    {
                        regulator->setLimits(_setLimitsMIN, _setLimitsMAX);
                        regulator->integral = constrain(regulator->integral, _setLimitsMIN, _setLimitsMAX);
                    }
                }
            }
            if (command == "setLimitsMAX")
            {
                if (param.size())
                {
                    _setLimitsMAX = param[0].valD;
                    if (regulator)
                    {
                        regulator->setLimits(_setLimitsMIN, _setLimitsMAX);
                        regulator->integral = constrain(regulator->integral, _setLimitsMIN, _setLimitsMAX);
                    }
                }
            }
            if (command == "KP")
            {
                if (param.size())
                {
                    _KP = param[0].valD;
                    if (regulator)
                    {
                        regulator->Kp = _KP;
                    }
                    else
                    {
                        instanceregulator(_KP, _KI, _KD, interval, _setDirection, _setLimitsMIN, _setLimitsMAX);
                    }
                }
            }
            if (command == "KI")
            {
                if (param.size())
                {
                    _KI = param[0].valD;
                    if (regulator)
                    {
                        float oldKi = regulator->Ki;
                        float oldIntegral = regulator->integral;
                        // Preserve current controller output to avoid abrupt jumps when changing Ki.
                        // Compute non-integral part (P + D). We cannot access prevInput (D term) so use just P-term.
                        float nonI = (regulator->setpoint - regulator->input) * regulator->Kp;
                        float desiredIntegral = regulator->output - nonI;
                        if (!isfinite(desiredIntegral)) desiredIntegral = 0;
                        regulator->integral = constrain(desiredIntegral, _setLimitsMIN, _setLimitsMAX);
                        regulator->Ki = _KI;
                        SerialPrint("i", F("ThermostatPID"), "KI changed from " + String(oldKi) + " to " + String(_KI) + ", integral: " + String(oldIntegral) + " -> " + String(regulator->integral));
                    }
                    else
                    {
                        instanceregulator(_KP, _KI, _KD, interval, _setDirection, _setLimitsMIN, _setLimitsMAX);
                    }
                }
            }
            if (command == "KD")
            {
                if (param.size())
                {
                    _KD = param[0].valD;
                    if (regulator)
                    {
                        regulator->Kd = _KD;
                    }
                    else
                    {
                        instanceregulator(_KP, _KI, _KD, interval, _setDirection, _setLimitsMIN, _setLimitsMAX);
                    }
                }
            }

            if (command == "setDirection")
            {
                if (param.size())
                {
                    _setDirection = param[0].valD;
                    if (regulator)
                    {
                        regulator->setDirection(_setDirection);
                        // invert integral when direction flips to preserve control state
                        regulator->integral = -regulator->integral;
                    }
                    else
                    {
                        instanceregulator(_KP, _KI, _KD, interval, _setDirection, _setLimitsMIN, _setLimitsMAX);
                    }
                }
            }
        }
        return {};
    }
    ~ThermostatPID()
    {
        delete regulator;
        regulator = nullptr;
    };
};

class ThermostatETK : public IoTItem
{
private:
    float pv, sp, outside_temp;
    float _iv_k;        // эквитермические кривые
    String _set_id;     // заданная температура
    String _term_id;    // термометр
    String _outside_id; // уличный термометр
    String interim;
    int enable = 1;

public:
    ThermostatETK(String parameters) : IoTItem(parameters)
    {
        //        jsonRead(parameters, "set_id", _set_id);
        //        jsonRead(parameters, "term_id", _term_id);
        jsonRead(parameters, "iv_k", _iv_k);
        jsonRead(parameters, "outside_id", _outside_id);
    }

protected:
    //===================================================================================================================
    //       Вычисляем температуру контура отпления, эквитермические кривые
    //===================================================================================================================
    float curve(float iv_k, float outside_temp)
    {
        float a = (-0.21 * iv_k) - 0.06;          // a = -0,21k — 0,06
        float b = (6.04 * iv_k) + 1.98;           // b = 6,04k + 1,98
        float c = (-5.06 * iv_k) + 18.06;         // с = -5,06k + 18,06
        float x = (-0.2 * outside_temp) + 5;      // x = -0.2*t1 + 5
        float temp_n = (a * x * x) + (b * x) + c; // Tn = ax2 + bx + c
        // Расчетная температура конура отопления
        float op = temp_n; // T = Tn
        // Ограничиваем температуру для ID-1
        op = constrain(op, 0, 100);
        return op;
    }

    void doByInterval()
    {
        //  уличный термометр
        IoTItem *tmp = findIoTItem(_outside_id);
        if (tmp)
        {
            interim = tmp->getValue();
            outside_temp = ::atof(interim.c_str());
        }
        if (_iv_k && outside_temp)
        {

            value.valD = curve(_iv_k, outside_temp);
            regEvent(value.valD, "ThermostatETK");
        }
    }
    IoTValue execute(String command, std::vector<IoTValue> &param)
    {
        if (param.size() == 1)
        {
            if (command == "set_iv_k")
            {
                if (param.size())
                {
                    _iv_k = param[0].valD;
                }
            }
        }
        return {};
    }
    ~ThermostatETK() {};
};

class ThermostatETK2 : public IoTItem
{
private:
    float pv, sp, outside_temp;
    float _iv_k;        // эквитермические кривые
    String _set_id;     // заданная температура
    String _term_id;    // термометр
    String _outside_id; // уличный термометр
    String interim;
    int enable = 1;

public:
    ThermostatETK2(String parameters) : IoTItem(parameters)
    {
        jsonRead(parameters, "set_id", _set_id);
        jsonRead(parameters, "term_id", _term_id);
        jsonRead(parameters, "iv_k", _iv_k);
        jsonRead(parameters, "outside_id", _outside_id);
    }

protected:
    //===================================================================================================================
    //       Вычисляем температуру контура отпления, эквитермические кривые с учётом влияния температуры в помещении
    //===================================================================================================================
    float curve2(float sp, float pv, float iv_k, float outside_temp)
    {
        // Расчет поправки (ошибки) термостата
        float error = sp - pv; // Tt = (Tu — T2) × 5
        float temp_t = error * 3.0;
        // Поправка на желаемую комнатную температуру
        // Температура контура отопления в зависимости от наружной температуры
        float a = (-0.21 * iv_k) - 0.06;          // a = -0,21k — 0,06
        float b = (6.04 * iv_k) + 1.98;           // b = 6,04k + 1,98
        float c = (-5.06 * iv_k) + 18.06;         // с = -5,06k + 18,06
        float x = (-0.2 * outside_temp) + 5;      // x = -0.2*t1 + 5
        float temp_n = (a * x * x) + (b * x) + c; // Tn = ax2 + bx + c
        // Расчетная температура конура отопления
        float op = temp_n + temp_t; // T = Tn + Tk + Tt
        // Ограничиваем температуру для ID-1
        op = constrain(op, 0, 100);
        return op;
    }

    void doByInterval()
    {
        // заданная температура
        IoTItem *tmp = findIoTItem(_set_id);
        if (tmp)
        {
            interim = tmp->getValue();
            sp = ::atof(interim.c_str());
        }
        // термометр
        tmp = findIoTItem(_term_id);
        if (tmp)
        {
            interim = tmp->getValue();
            pv = ::atof(interim.c_str());
        }
        //  уличный термометр
        tmp = findIoTItem(_outside_id);
        if (tmp)
        {
            interim = tmp->getValue();
            outside_temp = ::atof(interim.c_str());
        }
        if (sp && pv && _iv_k && outside_temp)
        {
            value.valD = curve2(sp, pv, _iv_k, outside_temp);
            regEvent(value.valD, "ThermostatETK2");
        }
    }
    IoTValue execute(String command, std::vector<IoTValue> &param)
    {
        if (param.size() == 1)
        {
            if (command == "set_iv_k")
            {
                if (param.size())
                {
                    _iv_k = param[0].valD;
                }
            }
        }
        return {};
    }
    ~ThermostatETK2() {};
};

//--------------------------------------------------------------//
// контрольциклов прогрева
// определяем фазы:
// фаза нагрева - промежуток времени от первого включения горелки до последнего выключения пока температура не превысит трешхолд

class ThermostatPRED : public IoTItem
{

private:
    String _set_id;         // заданная температура
    String _term_id;        // термометр
    String _rele;           // реле
    String _flame_id;       // статус горелки
    String _heating_enabled_id; // статус отопления
    int _debug = 1;
    float _onK = 0, _offK = 0, _burnK = 0.1f; 
    bool _flameOn = false, _heatingEnabled = false;
    float _gist = 0.01;        // гистерис
    float sp=0, pv=0, maxTemp=0, minTemp=0, onT=0, offT=0  ;
    String interim;
    int enable = 1;
    int _direction = 0;

    // Кэш указателей на виджеты, чтобы не вызывать findIoTItem() на каждом тике (O1).
    IoTItem *_set_item = nullptr;
    IoTItem *_term_item = nullptr;
    IoTItem *_rele_item = nullptr;
    IoTItem *_flame_item = nullptr;
    IoTItem *_heating_enabled_item = nullptr;

    unsigned long _burnBudget = 0;
//    unsigned long _heatSec = 0;        // длительность предыдущего прогрева, секунды
    unsigned long _burnSec = 0;        // накопленное реальное время горения пламени в цикле, секунды
    unsigned long _startMillis = 0;
    unsigned long _stopMillis = 0;
    unsigned long _lastBurnMillis = 0; // метка времени последнего тика горения пламени, мс
    unsigned long _maxSec = 0;         // секунды от stopHeating до текущего пика перегрева
    unsigned long _minSec = 0;         // секунды от startHeating до текущего минимума просадки
    unsigned long _prev_max_cicle_sec = 0;
    float _prev_max_temp = 0.0f;
    bool _heating = false;
    bool _waiting = false;
    bool _continuousBurn = false;
    unsigned long _waitingSEC = 0;
    bool _solarCycle = false; // флаг солнечного цикла, когда не греем в пик солнечного нагрева

public:
    ThermostatPRED(String parameters) : IoTItem(parameters)
    {
        jsonRead(parameters, "set_id", _set_id);
        jsonRead(parameters, "term_id", _term_id);
        jsonRead(parameters, "gist", _gist);
        jsonRead(parameters, "rele", _rele);
        jsonRead(parameters, "direction", _direction);
        jsonRead(parameters, "debug", _debug);
                jsonRead(parameters, "flame_id", _flame_id);
        if (_flame_id == "")
            _flame_id = F("isFlameOn");
        jsonRead(parameters, "heating_enabled_id", _heating_enabled_id);
        if (_heating_enabled_id == "")
            _heating_enabled_id = F("isHeatingEnabled");

        jsonRead(parameters, "onK", _onK);
        jsonRead(parameters, "offK", _offK);
        jsonRead(parameters, "burnK", _burnK);

    }
//----------------------новые функции------------------------------//
    // Поиск в кэше: указатель определяется один раз, виджет может появиться позже.
    IoTItem* getCachedItem(const String& id, IoTItem*& cached)
    {
        if (!cached && id.length()) cached = findIoTItem(id);
        return cached;
    }

    // Разбор строк статуса OpenTherm. Сначала проверяем латиницу - так надёжнее (V10).
    bool parseOtStatus(const String& value)
    {
        if (value.equalsIgnoreCase(F("1")) ||
            value.equalsIgnoreCase(F("true")) ||
            value.equalsIgnoreCase(F("on")))
            return true;
        if (value.indexOf(F("✅")) >= 0) return true;
        if (value.indexOf(F("🔥")) >= 0) return true;
        return false;
    }

    // считаем время работы горелки
     void updateFlameBurn(unsigned long now)
    {
        bool realHeatingBurn = _flameOn && _heatingEnabled;
        if (realHeatingBurn)
        {
            if (_lastBurnMillis)
                _burnSec += (now -_startMillis - _lastBurnMillis) / 1000;
            
        }
       _lastBurnMillis = now -_startMillis;
    }

    // Добавляет "key":<value> в json (по умолчанию с запятой в конце).
    void jsonAdd(String& json, const __FlashStringHelper* key, const String& value, bool comma = true)
    {
        json += key;
        json += value;
        if (comma)
            json += F(",");
    }
    void jsonAddStr(String& json, const __FlashStringHelper* key, const String& value, bool comma = true)
    {
        json += key;
        json += value;
        json += F("\"");
        if (comma)
            json += F(",");
    }
    // Публикуем снимок отладочного JSON только при включённой отладке (O4).
    void debugState(const String& event)
    {
        if (!_debug) return;

        String json = F("{");
        jsonAddStr(json, F("\"event\":\""), event);
        jsonAdd(json, F("\"sp\":"), String(sp, 2));
        jsonAdd(json, F("\"pv\":"), String(pv, 2));
        jsonAdd(json, F("\"maxTemp\":"), String(maxTemp, 2));
        jsonAdd(json, F("\"minTemp\":"), String(minTemp, 2));
        jsonAdd(json, F("\"maxSec\":"), String(_maxSec));
        jsonAdd(json, F("\"minSec\":"), String(_minSec));
        jsonAdd(json, F("\"solarCycle\":"), String(_solarCycle));
        jsonAdd(json, F("\"burnSec\":"), String(_burnSec));
        jsonAdd(json, F("\"burnBudget\":"), String(_burnBudget));
        jsonAdd(json, F("\"onT\":"), String(onT));
        jsonAdd(json, F("\"offT\":"), String(offT));
        jsonAdd(json, F("\"prev-max-cicle-sec\":"), String(_prev_max_cicle_sec));
        jsonAdd(json, F("\"prev-max-temp\":"), String(_prev_max_temp, 2), false);
        json += F("}");

        SerialPrint("i", F("ThermostatPRED"), json);
        publishData(String(_id.c_str()) + F("/debug"), json);
    }

    void startHeating(bool emergency = false)
    {
        if (_heating) return;
        _heating = true;
        _waiting = false;
        _continuousBurn = false;
        // начался нагрев сбрасываем предыдущий максимум температуры и длительность предыдущего инерционного прогрева
        _startMillis = millis();

        // Считаем _burnBudget  если было время старта прогрева и есть предыдущий максимум температуры
//       if(_prev_max_cicle_sec > 0 && _prev_max_temp && !_solarCycle) 
         recalcBurnBudget();

//        if (!_solarCycle) {
//        _prev_max_cicle_sec = _maxSec;
//        _prev_max_temp = maxTemp;
//        }
       
        _minSec = 0;
        minTemp = 0;
        _burnSec = 0;


        if (emergency)
        {
            setValue(F("аварийное включение"));
            debugState(F("emergency_heat_on"));
        }
        else
        {
            setValue(F("старт нагрева"));
            debugState(F("start_heating"));
        }
    }

    void stopHeating()
    {
        if (!_heating) return;

         recalcBurnBudget();
        _heating = false;
        _waiting = false;
        _continuousBurn = false;
        // нагрев закончился сбрасываем предыдущий минимум температуры и длительность предыдущего нагрева
        _stopMillis = millis();
        _maxSec = 0;
        maxTemp = 0;


        setValue(F("нагрев завершен"));
        debugState(F("stop_heating"));

    }
    
    void recalcBurnBudget()
    {
        long budget = 0;
        if (_burnSec)
        {
       
            float d = maxTemp - 0.1f;
            float base = (_burnSec / 2.0f) * _burnK;

            float correction;
            if (d >= 0.0f)
            {
                correction = base * d;                 // штраф (как раньше)
            }
            else
            {
                float bonusK = 6000.0f * (_burnK / 0.5f) * (_burnSec / 1800.0f);
                float bonus  = bonusK * (-d);
                float maxBonus = 0.5f * _burnSec;
                if (bonus > maxBonus) bonus = maxBonus;
                correction = -bonus;                   // бонус
            }

            budget = (long)_burnSec - (long)(correction + 0.5f);

            // НИЖНЯЯ ГРАНИЦА: не меньше половины времени прогрева
            long minBudget = (long)(_burnSec / 2);
            if (budget < minBudget) budget = minBudget;

        }

        if (budget > 3600L) budget = 3600L;            // верхний предел 1 час
        _burnBudget = (unsigned long)budget;
    }

    void setRelay(bool on)
    {
        IoTItem *relay = getCachedItem(_rele, _rele_item);
        if (!relay)
        {
            setValue(F("ошибка реле"));
            debugState(F("err_relay"));
            return;
        }
        relay->setValue((_direction ? (on ? F("0") : F("1")) : (on ? F("1") : F("0"))), true);
    }

//----------------------/новые функции------------------------------//
    
void doByInterval()
    {

        // заданная температура
        IoTItem *item = getCachedItem(_set_id, _set_item);
        if (!item || !item->isValueSet())
        {
            setValue(F("ошибка настройки термостата"));
            debugState(F("err_setpoint"));
            return;
        }
        sp = ::atof(item->getValue().c_str());

        item = getCachedItem(_term_id, _term_item);
        if (!item || !item->isValueSet())
        {
            setValue(F("ошибка датчика температуры"));
            debugState(F("err_sensor"));
            return;
        }
        pv = ::atof(item->getValue().c_str());

        // 1 читаем состояние отопления и горелки
         IoTItem *flameItem = getCachedItem(_flame_id, _flame_item);
        if (flameItem && flameItem->isValueSet())
            _flameOn = parseOtStatus(flameItem->getValue());

        IoTItem *heatingItem = getCachedItem(_heating_enabled_id, _heating_enabled_item);
        if (heatingItem && heatingItem->isValueSet())
            _heatingEnabled = parseOtStatus(heatingItem->getValue());
        
        // 2 считаем время работы горелки
        unsigned long now = millis();
        updateFlameBurn(now);
        

        // 3 считаем перегрев помещения
        if (pv > sp && (pv - sp) > maxTemp)
        {
            maxTemp = pv - sp;
            if (_stopMillis)
                _maxSec = (now - _stopMillis) / 1000;

            // Детектор солнечного цикла (V3): сравниваем секунды с секундами,
            // а перегрев с перегревом.
            if (_prev_max_cicle_sec > 0 && _prev_max_temp > 0 && _maxSec * 2 > _prev_max_cicle_sec && maxTemp * 2 > _prev_max_temp)
            {
                _solarCycle = true;
                setValue(F("солнечный нагрев"));
                debugState(F("solar_cycle"));
            }
            else
            {
                _solarCycle = false;
            }
            debugState(F("max_update"));
        }

        //  4 считаем просадку температуры помещения
         if (pv < sp && (sp - pv) > minTemp)
        {
            minTemp = sp - pv;
            if (_startMillis)
                _minSec = (now - _startMillis) / 1000;
            debugState(F("min_update"));
        }

       
        // Термостат
        if (_offK > 0){
        offT= sp + _gist - 0.0001 - maxTemp * _offK ;
        }else{
        offT= sp + _gist - 0.0001;    
        }
        if(_onK > 0){
        onT = sp - _gist + 0.0001 + minTemp * _onK;}
        else{
        onT = sp - _gist + 0.0001;    
        }

                // определяем циклы 
        // нагрев
          if (pv <= sp && enable )
          {
          startHeating();
          }
        // остывание
          if (pv >= offT + 0.03  && enable )
          {
          stopHeating();
          }





        // Бюджет горения не исчерпан, идет нагрев и установлен коэффициент burnK.
        if (_burnBudget > 0 && _burnSec < _burnBudget && _heating && !_waiting && !_continuousBurn && _burnK)
        {
            return;
        }   

        // Бюджет горения исчерпан: делаем паузу, если ещё не прогрелись.
        if (_burnBudget > 0 && _burnSec >= _burnBudget && _heating && !_waiting && !_continuousBurn)
        {
            //если помещение прогрелось
             if (pv >= offT  && enable)
                {
                    // SerialPrint("i", F("ThermostatPID"), "temp: " + String(pv) + " >= setpoint: " + String(sp + _gist));
                    // выключаем нагрев
                    setRelay(false);
                    setValue(F("пауза нагрева"));
//                    stopHeating();
                    return;
                
                }
            // если не прогрелось то делаем паузу    
                setRelay(false);
//              _heating = true;
                _waiting = true;
                _continuousBurn = false;
                unsigned long pauseMs = _burnBudget * 500UL;
                if (pauseMs > 900000UL) pauseMs = 900000UL; // ограничение 15 минут
                if (pauseMs < 1000UL) pauseMs = 1000UL;     // минимум 1 секунда
                _waitingSEC = now + pauseMs;
                setValue(F("пауза нагрева"));
                debugState(F("heat_pause_start"));
                return;
        }
         if (_waiting)
        {

            // Страховка: прерываем паузу, если в помещении уже достаточно тепло.
            if (pv >= offT && enable)
            {
//                stopHeating();
                return;
            }
            if ((long)(now - _waitingSEC) >= 0)
            {
                _waiting = false;
                _continuousBurn = true;
                setRelay(true);
                setValue(F("продолженный нагрев"));
                debugState(F("heat_continuous_start"));
            }
            else
            {
                setValue(F("пауза нагрева"));
                debugState(F("heat_pause"));
            }
            return;
        }

        
        if (_continuousBurn && pv >= offT && enable)
        {            
              // выключаем нагрев
              setRelay(false);
//              stopHeating();
              return;
        }







        // Публикуем debug
        debugState(F("doByInterval"));    

        
        // далее старая лгика GIST
        if (sp && _rele != "")
        {
            if (pv > -40 && pv < 120 && pv)
            {
                if (enable)
                {
                    setValue("штатный режим");
                }
                // работаем по основному датчику
                if (pv >= offT && enable)
                {
                    // SerialPrint("i", F("ThermostatPID"), "temp: " + String(pv) + " >= setpoint: " + String(sp + _gist));
                    // выключаем нагрев
                    setRelay(false);
//                    stopHeating();
                
                }
                

                // Включаем нагрев
                if (pv <= onT && enable )
                {
                    setRelay(true);
//                    startHeating();
                }
            }
            else
                {
                    if (enable)
                    {
                        setValue("ошибка датчика температуры");
                    }
                }
            
        }
        else
        {
            // если не заполнены настройки термостата
            setValue("ошибка настройки термостата");
        }

        
    }

    IoTValue execute(String command, std::vector<IoTValue> &param)
    {
        if (param.size() == 1)
        {
           IoTValue ret;
        if (command == "enable" && param.size() == 1)
        {
            enable = param[0].valD;
            setValue(enable ? F("включен") : F("выключен"));
            debugState(enable ? F("enabled") : F("disabled"));
        }
        else if (command == "onK" && param.size() == 1)
        {
            _onK = constrain(param[0].valD, 0.0, 1.0);
            ret.valD = _onK;
            ret.isDecimal = true;
            debugState(F("set_onK"));
        }
        else if (command == "offK" && param.size() == 1)
        {
            _offK = constrain(param[0].valD, 0.0, 1.0);
            ret.valD = _offK;
            ret.isDecimal = true;
            debugState(F("set_offK"));
        }
        else if (command == "burnK" && param.size() == 1)
        {
            _burnK = constrain(param[0].valD, 0.0, 1.0);
            ret.valD = _burnK;
            ret.isDecimal = true;
            debugState(F("set_burnK"));
        }
        else if (command == "setDirection")
            {
                if (param.size())
                {
                    _direction = param[0].valD;
                }
            }
        }
        return {};
    }

    ~ThermostatPRED() {};
};
//--------------------------------------------------------------//

void *getAPI_Thermostat(String subtype, String param)
{
    if (subtype == F("ThermostatGIST"))
    {
        return new ThermostatGIST(param);
    }
    else if (subtype == F("ThermostatPID"))
    {
        return new ThermostatPID(param);
    }
    else if (subtype == F("ThermostatETK"))
    {
        return new ThermostatETK(param);
    }
    else if (subtype == F("ThermostatETK2"))
    {
        return new ThermostatETK2(param);
    }
    else if (subtype == F("ThermostatPRED"))
    {
        return new ThermostatPRED(param);
    }
    //}

    return nullptr;
}