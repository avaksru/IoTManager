#include "Main.h"
#include <time.h>
#include "classes/IoTDB.h"
#include "classes/IoTBench.h"
#ifndef LIBRETINY
#include <Wire.h>
#endif
#include "DebugTrace.h"
#if defined(ESP32)
#include <esp_task_wdt.h>
#include <esp_log.h>
#endif
#if defined(esp32s2_4mb) || defined(esp32s3_16mb)
//#include <USB.h>
#endif

IoTScenario iotScen;  // объект управления сценарием

String volStrForSave = "";
// unsigned long currentMillis; // это сдесь лишнее
// unsigned long prevMillis;

void elementsLoop() {
    // передаем управление каждому элементу конфигурации для выполнения своих функций
    for (std::list<IoTItem *>::iterator it = IoTItems.begin(); it != IoTItems.end(); ++it) {
        if (benchTaskItem) benchTaskItem->preTaskFunction(String((*it)->getID().c_str()));
        (*it)->loop();
        if (benchTaskItem) benchTaskItem->postTaskFunction(String((*it)->getID().c_str()));
        // if ((*it)->iAmDead) {
        if (!((*it)->iAmLocal) && (*it)->getIntFromNet() == -1) {
            if ((*it)->fromPool()) {
                iotItemPool.destroy(*it);
            } else {
                delete *it;
            }
            IoTItems.erase(it);
            break;
        }
    }

    handleEvent();
}

#define SETUPBASE_ERRORMARKER 0
#define SETUPCONF_ERRORMARKER 1
#define SETUPSCEN_ERRORMARKER 2
#define SETUPINET_ERRORMARKER 3
#define SETUPLAST_ERRORMARKER 4
#define TICKER_ERRORMARKER 5
#define HTTP_ERRORMARKER 6
#define SOCKETS_ERRORMARKER 7
#define MQTT_ERRORMARKER 8
#define MODULES_ERRORMARKER 9

#define COUNTER_ERRORMARKER 4       // количество шагов счетчика
#define STEPPER_ERRORMARKER 100000  // размер шага счетчика интервала доверия выполнения блока кода мкс

#if defined(esp32_4mb) || defined(esp32_4mb3f) || defined(esp32_16mb) || defined(esp32cam_4mb)

static int IRAM_ATTR initErrorMarkerId = 0;  // ИД маркера
static int IRAM_ATTR errorMarkerId = 0;
static int IRAM_ATTR errorMarkerCounter = 0;

hw_timer_t *My_timer = NULL;
void IRAM_ATTR onTimer() {
    if (errorMarkerCounter >= 0) {
        if (errorMarkerCounter >= COUNTER_ERRORMARKER) {
            errorMarkerId = initErrorMarkerId;
            errorMarkerCounter = -1;
        } else
            errorMarkerCounter++;
    }
}
#endif

void initErrorMarker(int id) {
#if defined(esp32_4mb) || defined(esp32_4mb3f) || defined(esp32_16mb) || defined(esp32cam_4mb)
    initErrorMarkerId = id;
    errorMarkerCounter = 0;
#endif
}

void stopErrorMarker(int id) {
#if defined(esp32_4mb) || defined(esp32_4mb3f) || defined(esp32_16mb) || defined(esp32cam_4mb)
    errorMarkerCounter = -1;
    if (errorMarkerId)
        SerialPrint("I", "WARNING!", "A lazy (freezing loop more than " + (String)(COUNTER_ERRORMARKER * STEPPER_ERRORMARKER / 1000) + " ms) section has been found! With ID=" + (String)errorMarkerId);
    errorMarkerId = 0;
    initErrorMarkerId = 0;
#endif
}

void setup() {
    // task_wdt логи подавляем (шумные сообщения Watchdog). Сами Task Watchdog для
    // ESP32-C6/S3 больше НЕ отключаем (раньше здесь был esp_task_wdt_deinit(), и зависший
    // loop() некому было перезапустить): watchdog настраивает startWatchDog() ->
    // esp_task_wdt_reconfigure(WDT_TIMEOUT) + enableLoopWDT(), см. src/DebugTrace.cpp.
    #if defined(ESP32)
    esp_log_level_set("task_wdt", ESP_LOG_NONE);
    #endif

#if defined(esp32s2_4mb) || defined(esp32s3_16mb)
 //   USB.begin();
#endif
#if defined(esp32_4mb) || defined(esp32_4mb3f) || defined(esp32_16mb) || defined(esp32cam_4mb)
    My_timer = timerBegin(0, 80, true);
    timerAttachInterrupt(My_timer, &onTimer, true);
    timerAlarmWrite(My_timer, STEPPER_ERRORMARKER, true);
    timerAlarmEnable(My_timer);
    // timerAlarmDisable(My_timer);

    initErrorMarker(SETUPBASE_ERRORMARKER);
#endif

    Serial.begin(115200);
    Serial.flush();
    //----------- Отладка EXCEPTION (функции с заглушками для отключения) ---------
#if defined(RESTART_DEBUG_INFO)  
    //Привязка коллбэк функции для вызова при перезагрузке
    esp_register_shutdown_handler(debugUpdate);
#endif // RESTART_DEBUG_INFO
    // Печать или оправка отладочной информации
    printDebugTrace();
    startWatchDog();
    Serial.println();
    Serial.println(F("--------------started----------------"));

    // создание экземпляров классов
    // myNotAsyncActions = new NotAsync(do_LAST);

    // инициализация файловой системы
    fileSystemInit();
    Serial.println(F("------------------------"));
    Serial.println("FIRMWARE NAME     " + String(FIRMWARE_NAME));
    Serial.println("FIRMWARE VERSION  " + String(FIRMWARE_VERSION));
    Serial.println("WEB VERSION       " + getWebVersion());
    const String buildTime = String(BUILD_DAY) + "." + String(BUILD_MONTH) + "." + String(BUILD_YEAR) + " " + String(BUILD_HOUR) + ":" + String(BUILD_MIN) + ":" + String(BUILD_SEC);
    Serial.println("BUILD TIME        " + buildTime);
    Serial.println("ETH SUPPORT       W5500 (controlled by useEthernet/useWiFi settings)");
    jsonWriteStr_(errorsHeapJson, F("bt"), buildTime);
    Serial.println(F("------------------------"));

    // получение chip id
    setChipId();

    verifyFirmware();

    // синхронизация глобальных переменных с flash
    globalVarsSync();

    // Initialize MQTT mutex early, before any network event can call mqttInit().
    mqttMutexInit();

    stopErrorMarker(SETUPBASE_ERRORMARKER);

    initErrorMarker(SETUPCONF_ERRORMARKER);

    // настраиваем i2c шину
    int i2c, pinSCL, pinSDA, i2cFreq;
    jsonRead(settingsFlashJson, "pinSCL", pinSCL, false);
    jsonRead(settingsFlashJson, "pinSDA", pinSDA, false);
    jsonRead(settingsFlashJson, "i2cFreq", i2cFreq, false);
    jsonRead(settingsFlashJson, "i2c", i2c, false);
    //jsonWriteStr_(ssidListHeapJson, "0", "Scaning...");
    if (i2c != 0) {
#ifdef ESP32
        Wire.end();
        Wire.begin(pinSDA, pinSCL, (uint32_t)i2cFreq);
#elif defined(ESP8266)
        Wire.begin(pinSDA, pinSCL);
        Wire.setClock(i2cFreq);
#endif
        SerialPrint("i", "i2c", F("i2c pins overriding done"));
    }
#if defined(RESTART_DEBUG_INFO)
  esp_reset_reason_t esp_reason = esp_reset_reason();
  if (esp_reason == ESP_RST_UNKNOWN || esp_reason == ESP_RST_POWERON) 
    bootloop_panic_count = 0;
/*   else if (bootloop_panic_count == 3 || bootloop_panic_count == 0 ) bootloop_panic_count = 1;
  else if (bootloop_panic_count == 2) bootloop_panic_count = 3;
  else if (bootloop_panic_count == 1) bootloop_panic_count = 2;
  else bootloop_panic_count = 0; */
     Serial.println("bootloop_panic_count     " + String(bootloop_panic_count));
    if (bootloop_panic_count >3 )
    {
        //resetSettingsFlashByPanic();
        bootloop_panic_count = 0;
    }      
    if (bootloop_panic_count >= 3)
    {
        resetSettingsFlashByPanic();
        bootloop_panic_count = -1;
    } 
    if (bootloop_panic_count == -1)
    {
        SerialPrint("E", "CORE", F("CONFIG and SCENARIO reset !!!"));
        bootloop_panic_count = 0;
        ESP.restart();
    } 
#endif // RESTART_DEBUG_INFO
    stopErrorMarker(SETUPCONF_ERRORMARKER);

    initErrorMarker(SETUPSCEN_ERRORMARKER);

    // подготавливаем сценарии

    // создаем событие завершения инициализации основных моментов для возможности выполнения блока кода при загрузке

//    elementsLoop(); //Для работы MQTT Брокера перенес ниже, иначе брокер падает если вызван до routerConnect();

    stopErrorMarker(SETUPSCEN_ERRORMARKER);

    initErrorMarker(SETUPINET_ERRORMARKER);

// подключаемся к роутеру или Ethernet
#ifdef ESP8266
    routerConnect();
#else
    // Читаем флаги управления сетью (по умолчанию WiFi включён, Ethernet выключен — обратная совместимость)
    bool useEthernet = jsonReadBool(settingsFlashJson, "useEthernet");
    bool useWiFi     = jsonReadBool(settingsFlashJson, "useWiFi");

    // Ethernet (W5500) инициализируется только при useEthernet == 1.
    // При useEthernet == 0 SPI Ethernet не трогаем, чтобы не захватывать GPIO MOSI и т.д.
    bool ethReady = false;
    if (useEthernet) {
        SerialPrint("i", "NET", "Using Ethernet connection (W5500)");
        ethReady = ethernetInit();
        if (!ethReady) {
            SerialPrint("w", "NET", "Ethernet initialization failed at boot, will retry later");
        }
    } else {
        SerialPrint("i", "NET", "Ethernet disabled");
    }

    // WiFi инициализируется только при useWiFi == 1.
    // useWiFi == 0 + useEthernet == 1 => работаем только по Ethernet, WiFi полностью выключен.
    // useWiFi == 1 + useEthernet == 1 => работаем по Ethernet и WiFi (два DHCP-IP).
    if (useWiFi) {
        SerialPrint("i", "NET", "Using WiFi connection");
        WiFiUtilsItit();
    } else {
        SerialPrint("i", "NET", "WiFi disabled by config");
        WiFi.disconnect(true);
        WiFi.mode(WIFI_OFF);
    }
#endif
// инициализация Ethernet HTTP/WebSocket серверов только при живом Ethernet
#if defined(ESP32) || defined(ESP8266)
    if (ethReady) {
        ethernetServersInit();
    }
#endif

// инициализация асинхронного веб сервера и веб сокетов
#ifdef ASYNC_WEB_SERVER
    asyncWebServerInit();
#endif
#ifdef ASYNC_WEB_SOCKETS
    asyncWebSocketsInit();
#endif

// инициализация стандартного веб сервера и веб сокетов
#ifdef STANDARD_WEB_SERVER
    // Defer WebServer start until network is up (Ethernet/WiFi).
    // The lazy init is triggered from loop() on first isNetworkActive().
    // standWebServerInit();  // called lazily
#endif
#ifdef STANDARD_WEB_SOCKETS
    // Defer WebSocket server start until network is up.
    // standWebSocketsInit();  // called lazily
#endif

    stopErrorMarker(SETUPINET_ERRORMARKER);

    // Загружаем конфигурацию и сценарии после инициализации SPI/сети,
    // чтобы pinMode() модулей (в т.ч. GPIO 23) не перекрывались SPI.begin
    initErrorMarker(SETUPSCEN_ERRORMARKER);
    configure("/config.json");
    iotScen.loadScenario("/scenario.txt");
    createItemFromNet("onInit", "1", 1);
    stopErrorMarker(SETUPSCEN_ERRORMARKER);

    // bool postMsgTelegram;
    // if (!jsonRead(settingsFlashJson, "debugTraceMsgTlgrm", postMsgTelegram, false)) postMsgTelegram = 1;
    // sendDebugTraceAndFreeMemory(postMsgTelegram);
    
    initErrorMarker(SETUPLAST_ERRORMARKER);

    elementsLoop();
    // NTP
    ntpInit();

    // инициализация задач переодического выполнения
    periodicTasksInit();

#if defined(ESP8266)
    // Перенесли после получения IP, так как теперь работа WiFi асинхронная
    // запуск работы udp
    addThisDeviceToList();
    #ifdef UDP_ENABLED
    udpListningInit();
    udpBroadcastInit();
    #endif
#endif    
    // создаем событие завершения конфигурирования для возможности выполнения блока кода при загрузке
    createItemFromNet("onStart", "1", 1);

    // stInit();

    // настраиваем секундные обслуживания системы
    ts.add(
        TIMES, 1000, [&](void *) {
            // сохраняем значения IoTItems в файл каждую секунду, если были изменения (установлены маркеры на сохранение)
            if (needSaveValues) {
                syncValuesFlashJson();
                needSaveValues = false;
            }

            // проверяем все элементы на тухлость
            for (std::list<IoTItem *>::iterator it = IoTItems.begin(); it != IoTItems.end(); ++it) {
                (*it)->checkIntFromNet();

                // Serial.printf("[ITEM] size: %d, id: %s, int: %d, intnet: %d\n", sizeof(**it), (*it)->getID(), (*it)->getInterval(), (*it)->getIntFromNet());
            }
        },
        nullptr, true);

    // ловим пинги от WS (2сек) и дисконнектим если их нет 3 раза 6сек*2прохода = 12сек
    ts.add(
        PiWS, 12000, [&](void*) {
            if (isNetworkActive()) {
                for (size_t i = 0; i < WEBSOCKETS_CLIENT_MAX; i++)
                {
                    if (ws_clients[i] == 0) {
                        disconnectWSClient(i);
                        ws_clients[i]=-1;
                    }
                    if (ws_clients[i] > 0) { 
                        ws_clients[i]=0;
                    }

                }
            }
        },
        nullptr, true);

    // test
    //Serial.println("-------test start--------");
    //Serial.println("--------test end---------");

    stopErrorMarker(SETUPLAST_ERRORMARKER);
#if defined(RESTART_DEBUG_INFO)    
    bootloop_panic_count = 0;
#endif // RESTART_DEBUG_INFO
}

void loop() {
#if !defined(ESP8266)
    static bool udpFirstFlag = true;
    // Перенесли после получения IP, так как теперь работа WiFi асинхронная
    if (isNetworkActive() && udpFirstFlag) {
        udpFirstFlag = false;
        // запуск работы udp
        addThisDeviceToList();
        #ifdef UDP_ENABLED
        udpListningInit();
        udpBroadcastInit();
        #endif
    }
#endif    

#ifdef LOOP_DEBUG
    unsigned long st = millis();
#endif
    
    if (benchLoadItem) benchLoadItem->preLoadFunction();
    if (benchTaskItem) benchTaskItem->preTaskFunction("TickerScheduler");
    initErrorMarker(TICKER_ERRORMARKER);
    ts.update();
    stopErrorMarker(TICKER_ERRORMARKER);
    if (benchTaskItem) benchTaskItem->postTaskFunction("TickerScheduler");
    if (benchTaskItem) benchTaskItem->preTaskFunction("webServer");
#ifdef STANDARD_WEB_SERVER
    initErrorMarker(HTTP_ERRORMARKER);
    standWebServerLazyInit();
    if (standWebServerInitialized) {
        HTTP.handleClient();
    }
    stopErrorMarker(HTTP_ERRORMARKER);
#endif
    if (benchTaskItem) benchTaskItem->postTaskFunction("webServer");
    if (benchTaskItem) benchTaskItem->preTaskFunction("webSocket");
#ifdef STANDARD_WEB_SOCKETS
    initErrorMarker(SOCKETS_ERRORMARKER);
    standWebSocketsLazyInit();
    if (standWebSocketsInitialized) {
        // WiFi WS обслуживаем всегда: при активном Ethernet порт 81 по WiFi иначе
        // принимает TCP, но не отвечает на handshake ("Подключение через N сек.").
        standWebSocket.loop();
    }
    stopErrorMarker(SOCKETS_ERRORMARKER);
#endif
    if (benchTaskItem) benchTaskItem->postTaskFunction("webSocket");
    if (benchTaskItem) benchTaskItem->preTaskFunction("ethServers");
#if defined(ESP32) || defined(ESP8266)
    ethernetServersLoop();
#endif
    if (benchTaskItem) benchTaskItem->postTaskFunction("ethServers");

    // Periodically reevaluate network services: Ethernet may appear/disappear,
    // and WiFi web/WS servers should start as fallback when Ethernet is down.
    static unsigned long lastNetReevaluate = 0;
    static bool lastEthActive = false;
    static bool firstEvalDone = false;
    if (millis() - lastNetReevaluate > 5000) {
        lastNetReevaluate = millis();
        bool useEth = jsonReadBool(settingsFlashJson, "useEthernet");
        bool ethActive = useEth && isEthernetConnected();
        if (!firstEvalDone) {
            // First evaluation: sync with servers already started in setup()
            lastEthActive = ethActive;
            firstEvalDone = true;
            SerialPrint("i", "NET", "Network reevaluate init: Ethernet " + String(ethActive ? "active" : "inactive"));
        } else if (ethActive && !lastEthActive) {
            SerialPrint("i", "NET", "Ethernet became active, starting Ethernet servers");
            ethernetServersInit();
        } else if (!ethActive && lastEthActive) {
            SerialPrint("w", "NET", "Ethernet lost, stopping Ethernet servers");
            ethernetServersStop();
        }
        lastEthActive = ethActive;
    }

    if (benchTaskItem) benchTaskItem->preTaskFunction("mqtt");
    initErrorMarker(MQTT_ERRORMARKER);
    mqttLoop();
    stopErrorMarker(MQTT_ERRORMARKER);
    if (benchTaskItem) benchTaskItem->postTaskFunction("mqtt");
    initErrorMarker(MODULES_ERRORMARKER);
    elementsLoop();
    stopErrorMarker(MODULES_ERRORMARKER);
    if (benchLoadItem) benchLoadItem->postLoadFunction();
    // #ifdef LOOP_DEBUG
    //     loopPeriod = millis() - st;
    //     if (loopPeriod > 2) Serial.println(loopPeriod);
    // #endif
}

// отправка json
// #ifdef QUEUE_FROM_STR
//     if (sendJsonFiles) sendJsonFiles->loop();
// #endif

// if(millis()%2000==0){
//     //watch->settimeUnix(time(&iotTimeNow));
//     Serial.println(watch->gettime("d-m-Y, H:i:s, M"));
//     delay(1);
// }

// File dir = FileFS.open("/", "r");
// String out;
// printDirectory(dir, out);
// Serial.println(out);

//=======проверка очереди из структур=================

// myDB = new IoTDB;
// QueueItems myItem;
// myItem.myword = "word1";
// myDB->push(myItem);
// myItem.myword = "word2";
// myDB->push(myItem);
// myItem.myword = "word3";
// myDB->push(myItem);
// Serial.println(myDB->front().myword);
// Serial.println(myDB->front().myword);
// Serial.println(myDB->front().myword);

// Serial.println(FileList("lg"));
