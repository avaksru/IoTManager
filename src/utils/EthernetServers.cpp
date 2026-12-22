#include "utils/EthernetServers.h"

#if defined(ESP32S3) || defined(CONFIG_IDF_TARGET_ESP32S3)

void ethernetServersInit() {}
void ethernetServersStop() {}
void ethernetServersLoop() {}
boolean ethernetServersActive() { return false; }
void ethWsSendTXT(uint8_t, const String&) {}
void ethWsSendBIN(uint8_t, const uint8_t*, size_t, bool, bool) {}
void ethWsBroadcastTXT(const String&) {}
void ethWsBroadcastBIN(const uint8_t*, size_t) {}
int getEthWSClients() { return 0; }

#elif defined(ESP32) || defined(ESP8266)

#include "utils/EthernetClientHack.h"
#include "utils/EthernetUtils.h"
#include "utils/SerialPrint.h"
#include "utils/JsonUtils.h"
#include "WsServer.h"
#include "StandWebServer.h"
#include "ESPConfiguration.h"
#include "MqttClient.h"
#include "UpgradeFirm.h"
#include "EventsAndOrders.h"
#include "classes/IoTScenario.h"

#ifdef ESP32
#include <mbedtls/sha1.h>
#include <mbedtls/base64.h>
#elif defined(ESP8266)
#include <Hash.h>
#endif

extern IoTScenario iotScen;

#define ETH_HTTP_PORT 80
#define ETH_WS_PORT 81
#define ETH_WS_CLIENT_MAX 3
#define ETH_HTTP_READ_TIMEOUT 2000
#define ETH_WS_BUF_SIZE 1536
#define ETH_WS_MAX_FRAME 49152
#define ETH_HTTP_BUF_SIZE 1024
#define ETH_HTTP_MAX_BODY 65536
#define ETH_HTTP_BODY_TIMEOUT 3000

static EthernetServer ethHTTPServer(ETH_HTTP_PORT);
static EthernetServer ethWSServer(ETH_WS_PORT);

struct EthWsClient {
    EthernetClient client;  // owned client, created in-place via placement new
    bool connected = false;
    unsigned long lastPing = 0;
    unsigned long lastPong = 0;
    uint8_t* rxBuf = nullptr;
    size_t rxCap = 0;
    size_t rxLen = 0;
    bool inFrame = false;
    bool isFinal = false;
    uint8_t opCode = 0;
    size_t payloadLen = 0;
    size_t frameHeaderLen = 0;
    bool masked = false;
    uint8_t maskKey[4];

    EthWsClient() : client(MAX_SOCK_NUM) {}
};

static EthWsClient ethWsClients[ETH_WS_CLIENT_MAX];
static bool ethServersInitialized = false;

// ============================================================================
// HTTP helpers
// ============================================================================

static String urlDecode(const String& src) {
    String dst;
    dst.reserve(src.length());
    for (size_t i = 0; i < src.length(); i++) {
        if (src[i] == '+' ) {
            dst += ' ';
        } else if (src[i] == '%' && i + 2 < src.length()) {
            char hex[3] = { src[i+1], src[i+2], 0 };
            dst += (char)strtol(hex, nullptr, 16);
            i += 2;
        } else {
            dst += src[i];
        }
    }
    return dst;
}

static String toLowerCase(const String& s) {
    String out = s;
    for (size_t i = 0; i < out.length(); i++) {
        char c = out.charAt(i);
        if (c >= 'A' && c <= 'Z') out.setCharAt(i, c + 32);
    }
    return out;
}

static int indexOfIgnoreCase(const String& s, const String& needle) {
    return toLowerCase(s).indexOf(toLowerCase(needle));
}

static String getContentType(const String& filename) {
    String base = filename;
    // For .gz files determine type by the original extension
    if (base.endsWith(".gz")) {
        base.remove(base.length() - 3);
    }
    if (base.endsWith(".htm") || base.endsWith(".html")) return "text/html";
    if (base.endsWith(".css")) return "text/css";
    if (base.endsWith(".js")) return "application/javascript";
    if (base.endsWith(".json")) return "application/json";
    if (base.endsWith(".png")) return "image/png";
    if (base.endsWith(".jpg") || base.endsWith(".jpeg")) return "image/jpeg";
    if (base.endsWith(".gif")) return "image/gif";
    if (base.endsWith(".ico")) return "image/x-icon";
    if (base.endsWith(".svg")) return "image/svg+xml";
    if (base.endsWith(".txt")) return "text/plain";
    return "text/plain";
}

static bool serveFile(EthernetClient& client, String path) {
    if (path.endsWith("/")) path += "index.html";
    String gzPath = path + ".gz";
    if (!FileFS.exists(path)) {
        if (FileFS.exists(gzPath)) {
            path = gzPath;
        } else {
            SerialPrint("w", "ETH_HTTP", "File not found: " + path + " or " + gzPath);
            return false;
        }
    }

    File file = FileFS.open(path, "r");
    if (!file) {
        SerialPrint("w", "ETH_HTTP", "Failed to open: " + path);
        return false;
    }

    String contentType = getContentType(path);
    bool isGz = path.endsWith(".gz");

    client.print("HTTP/1.1 200 OK\r\n");
    client.print("Content-Type: " + contentType + "\r\n");
    if (isGz) {
        client.print("Content-Encoding: gzip\r\n");
    }
    // Cache build assets and favicon like the WiFi server does
    if (path.startsWith("/build/") || path == "/favicon.ico" || path == "/favicon.ico.gz") {
        client.print("Cache-Control: max-age=31536000\r\n");
    }
    client.print("Connection: close\r\n");
    client.print("\r\n");

    uint8_t buf[512];
    while (file.available()) {
        size_t n = file.read(buf, sizeof(buf));
        client.write(buf, n);
    }
    file.close();
    return true;
}

static void sendHttpError(EthernetClient& client, int code, const String& msg) {
    client.print("HTTP/1.1 " + String(code) + " " + msg + "\r\n");
    client.print("Content-Type: text/plain\r\n");
    client.print("Connection: close\r\n");
    client.print("\r\n");
    client.print(msg);
}

static void sendHttpOk(EthernetClient& client, const String& contentType, const String& body) {
    client.print("HTTP/1.1 200 OK\r\n");
    client.print("Content-Type: " + contentType + "\r\n");
    client.print("Connection: close\r\n");
    client.print("\r\n");
    client.print(body);
}

static String extractQueryArg(const String& query, const String& name) {
    int pos = query.indexOf(name + "=");
    if (pos < 0) return "";
    pos += name.length() + 1;
    int end = query.indexOf('&', pos);
    if (end < 0) end = query.length();
    return urlDecode(query.substring(pos, end));
}

// ============================================================================
// HTTP request handler
// ============================================================================

static void handleEthHTTPClient(EthernetClient& client) {
    unsigned long start = millis();
    String request;
    request.reserve(ETH_HTTP_BUF_SIZE);

    while (client.connected() && (millis() - start) < ETH_HTTP_READ_TIMEOUT) {
        while (client.available()) {
            char c = client.read();
            request += c;
            if (request.length() > ETH_HTTP_BUF_SIZE) break;
        }
        if (request.indexOf("\r\n\r\n") >= 0) break;
        delay(1);
    }

    if (request.length() == 0) {
        client.stop();
        return;
    }

    int firstLineEnd = request.indexOf("\r\n");
    if (firstLineEnd < 0) {
        sendHttpError(client, 400, "Bad Request");
        client.stop();
        return;
    }
    String firstLine = request.substring(0, firstLineEnd);

    // Split headers/body and read the rest of the body by Content-Length
    String body;
    String headers = request;
    int hdrEnd = request.indexOf("\r\n\r\n");
    if (hdrEnd >= 0) {
        headers = request.substring(0, hdrEnd);
        body = request.substring(hdrEnd + 4);
        int clPos = indexOfIgnoreCase(headers, "content-length:");
        size_t contentLength = 0;
        if (clPos >= 0) {
            contentLength = (size_t)headers.substring(clPos + 15).toInt();
        }
        if (contentLength > ETH_HTTP_MAX_BODY) {
            sendHttpError(client, 413, "Payload Too Large");
            client.stop();
            return;
        }
        body.reserve(contentLength);
        unsigned long bodyStart = millis();
        while (body.length() < contentLength && client.connected() && (millis() - bodyStart) < ETH_HTTP_BODY_TIMEOUT) {
            if (client.available()) {
                bodyStart = millis();
                while (client.available() && body.length() < contentLength) body += (char)client.read();
            } else {
                delay(1);
            }
        }
    }

    int sp1 = firstLine.indexOf(' ');
    int sp2 = firstLine.indexOf(' ', sp1 + 1);
    if (sp1 < 0 || sp2 < 0) {
        sendHttpError(client, 400, "Bad Request");
        client.stop();
        return;
    }

    String method = firstLine.substring(0, sp1);
    String uri = firstLine.substring(sp1 + 1, sp2);
    String query;
    int qm = uri.indexOf('?');
    if (qm >= 0) {
        query = uri.substring(qm + 1);
        uri = uri.substring(0, qm);
    }
    uri = urlDecode(uri);

    if (method == "GET" && uri == "/set") {
        String ssid = extractQueryArg(query, "routerssid");
        String pass = extractQueryArg(query, "routerpass");
        if (ssid.length() > 0) jsonWriteStr(settingsFlashJson, "routerssid", ssid);
        if (pass.length() > 0 || request.indexOf("routerpass=") >= 0) jsonWriteStr(settingsFlashJson, "routerpass", pass);
        syncSettingsFlashJson();
        sendHttpOk(client, "text/plain", "ok");
    }
    else if (method == "GET" && uri == "/restart") {
        sendHttpOk(client, "text/plain", "ok");
        client.flush();
        client.stop();
        ESP.restart();
        return;
    }
    else if (method == "GET" && uri == "/status") {
        String json = "{\"type\":\"" + String(FS_NAME) + "\",\"isOk\":\"true\",\"totalBytes\":\"" +
                      String(FileFS.totalBytes()) + "\",\"usedBytes\":\"" + String(FileFS.usedBytes()) + "\"}";
        sendHttpOk(client, "application/json", json);
    }
    else if (method == "GET" && uri == "/list") {
        String dir = extractQueryArg(query, "dir");
        if (dir == "") dir = "/";
        String output = "[";
        File root = FileFS.open(dir);
        if (root && root.isDirectory()) {
            File file = root.openNextFile();
            bool first = true;
            while (file) {
                if (!first) output += ',';
                first = false;
                output += "{\"type\":\"";
                output += (file.isDirectory() ? "dir" : "file");
                output += "\",\"name\":\"" + String(file.name()) + "\"";
                if (!file.isDirectory()) {
                    output += ",\"size\":\"" + String(file.size()) + "\"";
                }
                output += "}";
                file = root.openNextFile();
            }
        }
        output += "]";
        sendHttpOk(client, "text/json", output);
    }
    else if (method == "GET" && uri == "/edit") {
        if (!serveFile(client, "/edit.htm")) {
            sendHttpError(client, 404, "Not Found");
        }
    }
    else if (method == "GET" && uri == "/localota") {
        String page = "<form action='/localota' method='POST'><label>Server:</label><input type='text' name='server' value='http://192.168.1.2:5500'><input type='submit' value='Update'></form>";
        sendHttpOk(client, "text/html", page);
    }
    else if (method == "GET" && uri == "/localota_handler") {
        String serverValue = extractQueryArg(query, "server");
        if (serverValue.length() > 0) {
            upgrade_firmware(3, serverValue);
            sendHttpOk(client, "text/plain", "update started");
        } else {
            sendHttpError(client, 400, "missing server");
        }
    }
    else if (method == "GET") {
        if (!serveFile(client, uri)) {
            sendHttpError(client, 404, "Not Found");
        }
    }
    else if (method == "POST" && uri == "/edit") {
        int bpos = indexOfIgnoreCase(headers, "boundary=");
        bool saved = false;
        if (bpos >= 0) {
            String boundary = headers.substring(bpos + 9);
            int e = boundary.indexOf("\r\n");
            if (e >= 0) boundary.remove(e);
            boundary.trim();
            if (boundary.startsWith("\"")) boundary = boundary.substring(1, boundary.length() - 1);
            int fnPos = body.indexOf("filename=\"");
            int dataStart = body.indexOf("\r\n\r\n", fnPos < 0 ? 0 : fnPos);
            if (fnPos >= 0 && dataStart >= 0) {
                fnPos += 10;
                String filename = body.substring(fnPos, body.indexOf('"', fnPos));
                dataStart += 4;
                int dataEnd = body.lastIndexOf("\r\n--" + boundary);
                if (filename.length() > 0 && dataEnd >= dataStart) {
                    if (!filename.startsWith("/")) filename = "/" + filename;
                    File f = FileFS.open(filename, "w");
                    if (f) {
                        size_t len = dataEnd - dataStart;
                        saved = f.write((const uint8_t*)body.c_str() + dataStart, len) == len;
                        f.close();
                    }
                }
            }
        }
        if (saved) sendHttpOk(client, "text/plain", "");
        else sendHttpError(client, 500, "WRITE FAILED");
    }
    else if (method == "PUT" && uri == "/edit") {
        String path = extractQueryArg(query, "path");
        if (path.length() == 0) path = extractQueryArg(body, "path");
        String src = extractQueryArg(query, "src");
        if (src.length() == 0) src = extractQueryArg(body, "src");
        if (path.length() == 0 || path == "/") {
            sendHttpError(client, 400, "BAD PATH");
        } else if (FileFS.exists(path)) {
            sendHttpError(client, 400, "PATH FILE EXISTS");
        } else if (src.length() == 0) {
            bool ok;
            if (path.endsWith("/")) {
                path.remove(path.length() - 1);
                ok = FileFS.mkdir(path);
            } else {
                File f = FileFS.open(path, "w");
                ok = (bool)f;
                if (f) f.close();
            }
            if (ok) {
                int slash = path.lastIndexOf('/');
                sendHttpOk(client, "text/plain", slash > 0 ? path.substring(0, slash) : String("/"));
            } else {
                sendHttpError(client, 500, "CREATE FAILED");
            }
        } else if (!FileFS.exists(src)) {
            sendHttpError(client, 400, "SRC FILE NOT FOUND");
        } else if (FileFS.rename(src, path)) {
            sendHttpOk(client, "text/plain", "/");
        } else {
            sendHttpError(client, 500, "RENAME FAILED");
        }
    }
    else if (method == "DELETE" && uri == "/edit") {
        String path = extractQueryArg(query, "path");
        if (path.length() == 0) path = extractQueryArg(body, "path");
        if (path.length() == 0 || path == "/") {
            sendHttpError(client, 400, "BAD PATH");
        } else if (!FileFS.exists(path)) {
            sendHttpError(client, 404, "FileNotFound");
        } else {
            File f = FileFS.open(path);
            bool isDir = f && f.isDirectory();
            if (f) f.close();
            bool ok = isDir ? FileFS.rmdir(path) : FileFS.remove(path);
            if (ok) {
                int slash = path.lastIndexOf('/');
                sendHttpOk(client, "text/plain", slash > 0 ? path.substring(0, slash) : String("/"));
            } else {
                sendHttpError(client, 500, "DELETE FAILED");
            }
        }
    }
    else {
        sendHttpError(client, 405, "Method Not Allowed");
    }

    client.flush();
    client.stop();
}

// ============================================================================
// WebSocket helpers
// ============================================================================

static bool ethWsClientConnected(uint8_t clientNum) {
    if (clientNum >= ETH_WS_CLIENT_MAX) return false;
    return ethWsClients[clientNum].client.connected();
}

static void ethWsSendRaw(EthWsClient& ws, const uint8_t* data, size_t len, uint8_t opcode, bool fin = true) {
    if (!ws.client.connected()) return;

    uint8_t header[4];
    size_t headerLen = 2;
    header[0] = (fin ? 0x80 : 0x00) | opcode;

    if (len < 126) {
        header[1] = len;
    } else if (len < 65536) {
        header[1] = 126;
        header[2] = (len >> 8) & 0xFF;
        header[3] = len & 0xFF;
        headerLen = 4;
    } else {
        return;
    }

    ws.client.write(header, headerLen);
    ws.client.write(data, len);
}

void ethWsSendTXT(uint8_t clientNum, const String& msg) {
    if (clientNum >= ETH_WS_CLIENT_MAX) return;
    ethWsSendRaw(ethWsClients[clientNum], (const uint8_t*)msg.c_str(), msg.length(), 0x01);
}

void ethWsSendBIN(uint8_t clientNum, const uint8_t* data, size_t len, bool fin, bool continuation) {
    if (clientNum >= ETH_WS_CLIENT_MAX) return;
    uint8_t opcode = continuation ? 0x00 : 0x02;
    ethWsSendRaw(ethWsClients[clientNum], data, len, opcode, fin);
}

void ethWsBroadcastTXT(const String& msg) {
    for (int i = 0; i < ETH_WS_CLIENT_MAX; i++) {
        if (ethWsClients[i].connected) {
            ethWsSendTXT(i, msg);
        }
    }
}

void ethWsBroadcastBIN(const uint8_t* data, size_t len) {
    for (int i = 0; i < ETH_WS_CLIENT_MAX; i++) {
        if (ethWsClients[i].connected) {
            ethWsSendBIN(i, data, len);
        }
    }
}

int getEthWSClients() {
    int n = 0;
    for (int i = 0; i < ETH_WS_CLIENT_MAX; i++) {
        if (ethWsClients[i].connected && ethWsClientConnected(i)) n++;
    }
    return n;
}

static void ethWsDisconnect(uint8_t clientNum, const String& reason = "") {
    if (clientNum >= ETH_WS_CLIENT_MAX) return;
    SerialPrint("i", "ETH_WS", "client " + String(clientNum) + " disconnecting" + (reason.length() ? " (" + reason + ")" : ""));
    ethWsClients[clientNum].client.stop();
    // Destroy the old client in-place and recreate a detached placeholder so
    // the slot can accept a new connection via placement new later.
    ethWsClients[clientNum].client.~EthernetClient();
    new (&ethWsClients[clientNum].client) EthernetClient(MAX_SOCK_NUM);
    ethWsClients[clientNum].connected = false;
    ethWsClients[clientNum].rxLen = 0;
    if (ethWsClients[clientNum].rxBuf) {
        free(ethWsClients[clientNum].rxBuf);
        ethWsClients[clientNum].rxBuf = nullptr;
        ethWsClients[clientNum].rxCap = 0;
    }
    ethWsClients[clientNum].inFrame = false;
    ethWsClients[clientNum].lastPing = 0;
    ethWsClients[clientNum].lastPong = 0;
    SerialPrint("i", "ETH_WS", "client " + String(clientNum) + " disconnected");
}

static String computeWebSocketAcceptKey(const String& key) {
    String magic = key + "258EAFA5-E914-47DA-95CA-C5AB0DC85B11";
    uint8_t sha1Hash[20];
#ifdef ESP32
    mbedtls_sha1((const unsigned char*)magic.c_str(), magic.length(), sha1Hash);
    size_t outLen = 0;
    uint8_t b64Buf[64];
    mbedtls_base64_encode(b64Buf, sizeof(b64Buf), &outLen, sha1Hash, 20);
    // outLen уже без завершающего '\0'
    return String((char*)b64Buf, (unsigned int)outLen);
#elif defined(ESP8266)
    sha1(sha1Hash, (const uint8_t*)magic.c_str(), magic.length());
    return base64::encode(sha1Hash, 20);
#endif
    return "";
}

// ============================================================================
// WebSocket file sender (analog of sendFileToWsByFrames for Ethernet clients)
// ============================================================================

static void sendFileToWsByFramesEth(uint8_t clientNum, const String& filename, const String& header, const String& json) {
    if (clientNum >= ETH_WS_CLIENT_MAX || !ethWsClients[clientNum].connected) return;
    if (header.length() != 6) {
        SerialPrint("E", "ETH_WS", F("wrong header size"));
        return;
    }

    auto path = filepath(filename);
    auto file = FileFS.open(path, "r");
    if (!file) {
        SerialPrint("E", "ETH_WS", F("read file error"));
        return;
    }

    char buf[32];
    sprintf(buf, "%04d", json.length() + 12);
    String data = header + "|" + String(buf) + "|" + json;
    size_t headerSize = data.length();

    const size_t frameSize = 1024;
    uint8_t* frameBuf = new uint8_t[frameSize];

    int i = 0;
    while (file.available()) {
        size_t payloadSize;
        bool fin;
        bool continuation;
        if (i == 0) {
            data.toCharArray((char*)frameBuf, frameSize);
            payloadSize = file.read(frameBuf + headerSize, frameSize - headerSize);
            fin = (payloadSize < frameSize - headerSize);
            continuation = false;
        } else {
            payloadSize = file.read(frameBuf, frameSize);
            headerSize = 0;
            fin = (payloadSize < frameSize);
            continuation = true;
        }
        if (payloadSize) {
            ethWsSendBIN(clientNum, frameBuf, headerSize + payloadSize, fin, continuation);
        }
        if (payloadSize == 0) break;
        i++;
    }
    delete[] frameBuf;
    file.close();
}

// ============================================================================
// WebSocket handshake
// ============================================================================

static bool handleWsHandshake(EthernetClient& client, const String& request) {
    int keyPos = indexOfIgnoreCase(request, "sec-websocket-key:");
    if (keyPos < 0) {
        SerialPrint("w", "ETH_WS", "Handshake missing Sec-WebSocket-Key");
        client.print("HTTP/1.1 400 Bad Request\r\nConnection: close\r\n\r\n");
        return false;
    }
    int keyStart = request.indexOf(':', keyPos) + 1;
    int keyEnd = request.indexOf("\r\n", keyStart);
    if (keyStart < 0 || keyEnd < 0 || keyEnd <= keyStart) {
        SerialPrint("w", "ETH_WS", "Malformed Sec-WebSocket-Key header");
        client.print("HTTP/1.1 400 Bad Request\r\nConnection: close\r\n\r\n");
        return false;
    }
    String key = request.substring(keyStart, keyEnd);
    key.trim();
    if (key.length() == 0) {
        SerialPrint("w", "ETH_WS", "Empty Sec-WebSocket-Key");
        client.print("HTTP/1.1 400 Bad Request\r\nConnection: close\r\n\r\n");
        return false;
    }

    String accept = computeWebSocketAcceptKey(key);

    String response = "HTTP/1.1 101 Switching Protocols\r\n";
    response += "Upgrade: websocket\r\n";
    response += "Connection: Upgrade\r\n";
    response += "Sec-WebSocket-Accept: " + accept + "\r\n";
    response += "\r\n";
    size_t sent = client.print(response);
    client.flush();
    SerialPrint("i", "ETH_WS", "Handshake sent " + String(sent) + " bytes (avail=" + String(client.availableForWrite()) + "), accept=" + accept + " sock=" + String(client.getSocketNumber()) + " status=" + String(client.status()));
    return true;
}

// ============================================================================
// WebSocket message dispatcher
// ============================================================================

static void dispatchEthWsText(uint8_t clientNum, const String& header, uint8_t* payload, size_t payloadLen, size_t headerLen) {
    SerialPrint("i", "ETH_WS", "dispatch client " + String(clientNum) + " header=" + header);

    // ping
    if (header == "/pi|") {
        ethWsSendTXT(clientNum, "/po|");
        return;
    }

    // layout
    if (header == "/|") {
        sendFileToWsByFramesEth(clientNum, "/layout.json", "layout", "");
        return;
    }

    // params
    if (header == "/params|") {
        String params = "{}";
        for (std::list<IoTItem*>::iterator it = IoTItems.begin(); it != IoTItems.end(); ++it) {
            const std::string& subtype = (*it)->getSubtype();
            if (subtype != "Loging" && subtype != "LogingDaily") {
                if ((*it)->iAmLocal) jsonWriteStr(params, String((*it)->getID().c_str()), (*it)->getValue());
            }
        }
        String msg = "params|0012|" + params;
        ethWsSendBIN(clientNum, (const uint8_t*)msg.c_str(), msg.length());

        for (std::list<IoTItem*>::iterator it = IoTItems.begin(); it != IoTItems.end(); ++it) {
            if ((*it)->iAmLocal) (*it)->onMqttWsAppConnectEvent();
        }
        return;
    }

    // config / connection / system / dev / list pages
    if (header == "/config|") {
        sendFileToWsByFramesEth(clientNum, "/items.json", "itemsj", "");
        sendFileToWsByFramesEth(clientNum, "/widgets.json", "widget", "");
        sendFileToWsByFramesEth(clientNum, "/config.json", "config", "");
        sendFileToWsByFramesEth(clientNum, "/scenario.txt", "scenar", "");
        String sett = "settin|0012|" + settingsFlashJson;
        ethWsSendBIN(clientNum, (const uint8_t*)sett.c_str(), sett.length());
        return;
    }

    if (header == "/connection|") {
        sendFileToWsByFramesEth(clientNum, "/widgets.json", "widget", "");
        sendFileToWsByFramesEth(clientNum, "/config.json", "config", "");
        String sett = "settin|0012|" + settingsFlashJson;
        ethWsSendBIN(clientNum, (const uint8_t*)sett.c_str(), sett.length());
        String ssidList = ssidListHeapJson.length() ? ssidListHeapJson : String("{}");
        String sl = "ssidli|0012|" + ssidList;
        ethWsSendBIN(clientNum, (const uint8_t*)sl.c_str(), sl.length());
        String err = "errors|0012|" + errorsHeapJson;
        ethWsSendBIN(clientNum, (const uint8_t*)err.c_str(), err.length());
        return;
    }

    if (header == "/system|") {
        String err = "errors|0012|" + errorsHeapJson;
        ethWsSendBIN(clientNum, (const uint8_t*)err.c_str(), err.length());
        String sett = "settin|0012|" + settingsFlashJson;
        ethWsSendBIN(clientNum, (const uint8_t*)sett.c_str(), sett.length());
        return;
    }

    if (header == "/dev|") {
        sendFileToWsByFramesEth(clientNum, "/config.json", "config", "");
        sendFileToWsByFramesEth(clientNum, "/items.json", "itemsj", "");
        return;
    }

    if (header == "/list|") {
        String sett = "settin|0012|" + settingsFlashJson;
        ethWsSendBIN(clientNum, (const uint8_t*)sett.c_str(), sett.length());
        return;
    }

    // profile / OTA page
    if (header == "/profile|") {
        sendFileToWsByFramesEth(clientNum, "/ota.json", "otaupd", "");
        if (FileFS.exists("/myProfile.json")) {
            sendFileToWsByFramesEth(clientNum, "/myProfile.json", "prfile", "");
        } else if (FileFS.exists("/flashProfile.json")) {
            sendFileToWsByFramesEth(clientNum, "/flashProfile.json", "prfile", "");
        }
        return;
    }

    // save settings.json
    if (header == "/sgnittes|") {
        String json;
        writeUint8tToString(payload, payloadLen, headerLen, json);
        settingsFlashJson = json;
        writeFileUint8tByFrames("settings.json", payload, payloadLen, headerLen, 256);
        String err = "errors|0012|" + errorsHeapJson;
        ethWsSendBIN(clientNum, (const uint8_t*)err.c_str(), err.length());
        addThisDeviceToList();
        return;
    }

    // save config.json
    if (header == "/gifnoc|") {
        writeFileUint8tByFrames("config.json", payload, payloadLen, headerLen, 256);
        return;
    }

    // save layout.json
    if (header == "/tuoyal|") {
        writeFileUint8tByFrames("layout.json", payload, payloadLen, headerLen, 256);
        return;
    }

    // save scenario + reconfigure
    if (header == "/oiranecs|") {
        writeFileUint8tByFrames("scenario.txt", payload, payloadLen, headerLen, 256);
        clearConfigure();
        globalVarsSync();
        configure("/config.json");
        iotScen.loadScenario("/scenario.txt");
        createItemFromNet("onStart", "1", 1);
        if (HOMEdDiscovery) HOMEdDiscovery->mqttSubscribeDiscovery();
        if (HADiscovery) HADiscovery->mqttSubscribeDiscovery();
        if (HOMEdDiscovery || HADiscovery) {
            for (std::list<IoTItem*>::iterator it = IoTItems.begin(); it != IoTItems.end(); ++it) {
                if ((*it)->iAmLocal) {
                    if ((*it)->isValueSet()) publishStatusMqtt(String((*it)->getID().c_str()), (*it)->getValue());
                    (*it)->onMqttWsAppConnectEvent();
                }
            }
        }
        return;
    }

    // mqtt reconnect
    if (header == "/mqtt|") {
        String sett = "settin|0012|" + settingsFlashJson;
        ethWsSendBIN(clientNum, (const uint8_t*)sett.c_str(), sett.length());
        handleMqttStatus(false, 8);
        mqttReconnect();
        String err = "errors|0012|" + errorsHeapJson;
        ethWsSendBIN(clientNum, (const uint8_t*)err.c_str(), err.length());
        return;
    }

    // scan wifi
    if (header == "/scan|") {
        String ssidList = "{}";
        jsonWriteStr_(ssidList, "0", "Scanning...");
        String sl = "ssidli|0012|" + ssidList;
        ethWsSendBIN(clientNum, (const uint8_t*)sl.c_str(), sl.length());
#ifdef WIFI_ASYNC
        ScanAsync();
#endif
        return;
    }

    // reboot
    if (header == "/reboot|") {
        ESP.restart();
        return;
    }

    // clean logs
    if (header == "/clean|") {
        cleanLogs();
        return;
    }

    // firmware update
    if (header == "/update|") {
        String path;
        writeUint8tToString(payload, payloadLen, headerLen, path);
        upgrade_firmware(3, path);
        return;
    }

    // control command from dashboard
    if (header == "/control|") {
        String msg;
        writeUint8tToString(payload, payloadLen, headerLen, msg);
        String key = selectFromMarkerToMarker(msg, "/", 0);
        String value = selectFromMarkerToMarker(msg, "/", 1);
        generateOrder(key, value);
        SerialPrint("i", F("=>ETH_WS"), "Control: " + key + " = " + value);
        return;
    }

    // test
    if (header == "/tst|") {
        ethWsSendTXT(clientNum, "/tstr|");
        return;
    }

    SerialPrint("w", "ETH_WS", "Unknown header: " + header);
}

// ============================================================================
// WebSocket frame processing
// ============================================================================

static void processEthWsClient(uint8_t clientNum) {
    EthWsClient& ws = ethWsClients[clientNum];
    if (!ethWsClientConnected(clientNum)) {
        if (ws.connected) {
            uint8_t st = ws.client.status();
            SerialPrint("i", "ETH_WS", "client " + String(clientNum) + " not connected status=" + String(st) + " avail=" + String(ws.client.available()));
            ethWsDisconnect(clientNum, "not connected");
        }
        return;
    }

    // heartbeat
    if (millis() - ws.lastPing > 10000) {
        if (millis() - ws.lastPong > 25000) {
            ethWsDisconnect(clientNum, "pong timeout");
            return;
        }
        uint8_t ping = 0;
        ethWsSendRaw(ws, &ping, 0, 0x09);
        ws.lastPing = millis();
        SerialPrint("i", "ETH_WS", "ping client " + String(clientNum));
    }

    // read data
    while (ws.client.available()) {
        if (!ws.rxBuf) {
            ws.rxBuf = (uint8_t*)malloc(ETH_WS_BUF_SIZE);
            ws.rxCap = ETH_WS_BUF_SIZE;
            ws.rxLen = 0;
            ws.inFrame = false;
            if (!ws.rxBuf) {
                ethWsDisconnect(clientNum, "no memory");
                return;
            }
        }
        if (ws.rxLen >= ws.rxCap) {
            ethWsDisconnect(clientNum, "rx overflow");
            return;
        }
        size_t room = ws.rxCap - ws.rxLen;
        size_t avail = ws.client.available();
        int n = ws.client.read(ws.rxBuf + ws.rxLen, avail < room ? avail : room);
        if (n <= 0) break;
        ws.rxLen += n;

        while (true) {
            if (!ws.inFrame) {
                if (ws.rxLen < 2) break;

                uint8_t b0 = ws.rxBuf[0];
                uint8_t b1 = ws.rxBuf[1];
                size_t len = b1 & 0x7F;
                size_t hdr = 2;
                if (len == 126) {
                    if (ws.rxLen < 4) break;
                    len = ((size_t)ws.rxBuf[2] << 8) | ws.rxBuf[3];
                    hdr = 4;
                } else if (len == 127) {
                    ethWsDisconnect(clientNum, "frame too large");
                    return;
                }
                bool masked = (b1 & 0x80) != 0;
                if (masked) hdr += 4;
                if (hdr + len > ETH_WS_MAX_FRAME) {
                    ethWsDisconnect(clientNum, "frame too large");
                    return;
                }
                if (ws.rxLen < hdr) break;

                ws.isFinal = (b0 & 0x80) != 0;
                ws.opCode = b0 & 0x0F;
                ws.masked = masked;
                ws.payloadLen = len;
                ws.frameHeaderLen = hdr;
                ws.inFrame = true;

                if (hdr + len > ws.rxCap) {
                    uint8_t* nb = (uint8_t*)realloc(ws.rxBuf, hdr + len);
                    if (!nb) {
                        ethWsDisconnect(clientNum, "no memory");
                        return;
                    }
                    ws.rxBuf = nb;
                    ws.rxCap = hdr + len;
                }
            }

            if (ws.rxLen < ws.frameHeaderLen + ws.payloadLen) break;

        // frame complete
        size_t payloadStart = ws.frameHeaderLen;
        if (ws.masked) {
            size_t maskStart = ws.frameHeaderLen - 4;
            for (size_t i = 0; i < 4; i++) ws.maskKey[i] = ws.rxBuf[maskStart + i];
            for (size_t i = 0; i < ws.payloadLen; i++) {
                ws.rxBuf[payloadStart + i] ^= ws.maskKey[i % 4];
            }
        }

        if (ws.opCode == 0x08) {
            ethWsDisconnect(clientNum, "close frame");
            return;
        } else if (ws.opCode == 0x09) {
            ethWsSendRaw(ws, ws.rxBuf + payloadStart, ws.payloadLen, 0x0A);
            SerialPrint("i", "ETH_WS", "pong sent client " + String(clientNum));
        } else if (ws.opCode == 0x0A) {
            ws.lastPong = millis();
            SerialPrint("i", "ETH_WS", "pong received client " + String(clientNum));
        } else if (ws.opCode == 0x01 || ws.opCode == 0x02) {
            ws.lastPong = millis();

            size_t maxHeader = 15;
            size_t hLen = 0;
            String header;
            bool found = false;
            for (size_t i = 0; i < (ws.payloadLen < maxHeader ? ws.payloadLen : maxHeader); i++) {
                char c = (char)ws.rxBuf[payloadStart + i];
                header += c;
                hLen++;
                if (c == '|') {
                    found = true;
                    break;
                }
            }
            if (found) {
                dispatchEthWsText(clientNum, header, ws.rxBuf + payloadStart, ws.payloadLen, hLen);
            }
        }

        size_t consumed = ws.frameHeaderLen + ws.payloadLen;
        if (ws.rxLen > consumed) {
            memmove(ws.rxBuf, ws.rxBuf + consumed, ws.rxLen - consumed);
            ws.rxLen -= consumed;
        } else {
            ws.rxLen = 0;
        }
        ws.inFrame = false;

        if (ws.rxLen == 0 && ws.rxCap > ETH_WS_BUF_SIZE) {
            free(ws.rxBuf);
            ws.rxBuf = nullptr;
            ws.rxCap = 0;
        }
        if (!ws.rxBuf) break;
        }
    }
}

static int findFreeEthWsSlot() {
    for (int i = 0; i < ETH_WS_CLIENT_MAX; i++) {
        if (!ethWsClients[i].connected || !ethWsClientConnected(i)) return i;
    }
    return -1;
}

static void acceptEthWSClients() {
    // Use accept() instead of available(). accept() detaches the socket from the
    // EthernetServer (sets server_port[sock] = 0), so the server will not return
    // this socket again and will not accidentally close it. The handshake data is
    // already buffered by W5500, so we can read it immediately.
    EthernetClient client = ethWSServer.accept();
    if (!client) return;

    String request;
    unsigned long start = millis();
    while (client.connected() && (millis() - start) < 2000) {
        while (client.available()) {
            char c = client.read();
            request += c;
            if (request.indexOf("\r\n\r\n") >= 0) break;
        }
        if (request.indexOf("\r\n\r\n") >= 0) break;
        delay(1);
    }

    SerialPrint("i", "ETH_WS", "WS request " + String(request.length()) + " bytes, connected=" + String(client.connected()));

    if (indexOfIgnoreCase(request, "upgrade: websocket") < 0) {
        SerialPrint("w", "ETH_WS", "Not a websocket request: " + request.substring(0, 80));
        client.stop();
        return;
    }

    if (indexOfIgnoreCase(request, "connection:") < 0 ||
        indexOfIgnoreCase(request, "upgrade") < indexOfIgnoreCase(request, "connection:")) {
        // Browser may send "Connection: keep-alive, Upgrade" — accept if Upgrade is present anywhere in Connection value
        int connPos = indexOfIgnoreCase(request, "connection:");
        bool hasUpgradeInConn = false;
        if (connPos >= 0) {
            int connValStart = request.indexOf(':', connPos) + 1;
            int connValEnd = request.indexOf("\r\n", connValStart);
            if (connValEnd > connValStart) {
                String connVal = request.substring(connValStart, connValEnd);
                if (indexOfIgnoreCase(connVal, "upgrade") >= 0) hasUpgradeInConn = true;
            }
        }
        if (!hasUpgradeInConn) {
            SerialPrint("w", "ETH_WS", "Missing Connection: Upgrade header");
            client.stop();
            return;
        }
    }

    int slot = findFreeEthWsSlot();
    if (slot < 0) {
        client.print("HTTP/1.1 503 Service Unavailable\r\nConnection: close\r\n\r\n");
        client.stop();
        return;
    }

    if (!handleWsHandshake(client, request)) {
        client.stop();
        return;
    }

    IPAddress remoteIP = client.remoteIP();
    // Detach the local temporary EthernetClient from the W5500 socket before it
    // is destroyed, so its destructor does not close the connection. Then
    // construct the slot client with the socket number directly.
    uint8_t sock = client.getSocketNumber();
    uint8_t statusBefore = client.status();
    SerialPrint("i", "ETH_WS", "pre-detach sock=" + String(sock) + " status=" + String(statusBefore) + " connected=" + String(client.connected()));
    client.detachSocket();
    SerialPrint("i", "ETH_WS", "post-detach local sock=" + String(client.getSocketNumber()));
    ethWsClients[slot].client.~EthernetClient();
    new (&ethWsClients[slot].client) EthernetClient(sock);
    uint8_t statusAfter = ethWsClients[slot].client.status();
    SerialPrint("i", "ETH_WS", "post-place slot sock=" + String(ethWsClients[slot].client.getSocketNumber()) + " status=" + String(statusAfter) + " connected=" + String(ethWsClients[slot].client.connected()));

    if (!ethWsClients[slot].client.connected()) {
        SerialPrint("w", "ETH_WS", "new client not connected, aborting");
        return;
    }
    ethWsClients[slot].connected = true;
    ethWsClients[slot].rxLen = 0;
    ethWsClients[slot].inFrame = false;
    ethWsClients[slot].lastPing = millis();
    ethWsClients[slot].lastPong = millis();
    SerialPrint("i", "ETH_WS", "client " + String(slot) + " connected from " + remoteIP.toString() + ", sock=" + String(ethWsClients[slot].client.getSocketNumber()));
}



// ============================================================================
// Public API
// ============================================================================

void ethernetServersInit() {
    if (ethServersInitialized) return;
    if (!jsonReadBool(settingsFlashJson, "useEthernet")) {
        // Ethernet не включён — не резервируем W5500-сокеты под серверы.
        return;
    }
    if (!isEthernetConnected()) {
        // Ethernet не поднял IP — не стартуем серверы, чтобы порт 80/81 остался
        // доступен для WiFi fallback.
        SerialPrint("i", "ETH", "Ethernet servers not started (Ethernet not connected)");
        return;
    }
    ethHTTPServer.begin(0);
    ethWSServer.begin(0);
    ethServersInitialized = true;
    for (int i = 0; i < ETH_WS_CLIENT_MAX; i++) {
        ethWsClients[i].connected = false;
        ethWsClients[i].rxLen = 0;
    }
    SerialPrint("i", "ETH", "Ethernet HTTP/WS servers initialized");
}

void ethernetServersStop() {
    if (!ethServersInitialized) return;
    for (int i = 0; i < ETH_WS_CLIENT_MAX; i++) {
        if (ethWsClients[i].connected) ethWsDisconnect(i);
    }
    ethServersInitialized = false;
    SerialPrint("i", "ETH", "Ethernet HTTP/WS servers stopped");
}

boolean ethernetServersActive() {
    bool useEth = jsonReadBool(settingsFlashJson, "useEthernet");
    return ethServersInitialized && useEth && isEthernetConnected();
}

void ethernetServersLoop() {
    if (!ethServersInitialized) return;

    if (!isEthernetConnected()) {
        for (int i = 0; i < ETH_WS_CLIENT_MAX; i++) {
            if (ethWsClients[i].connected) ethWsDisconnect(i, "ethernet down");
        }
        return;
    }

    // HTTP
    EthernetClient httpClient = ethHTTPServer.available();
    if (httpClient) {
        handleEthHTTPClient(httpClient);
    }

    // WebSocket
    acceptEthWSClients();
    for (int i = 0; i < ETH_WS_CLIENT_MAX; i++) {
        processEthWsClient(i);
    }
}

#endif // defined(ESP32) || defined(ESP8266)
