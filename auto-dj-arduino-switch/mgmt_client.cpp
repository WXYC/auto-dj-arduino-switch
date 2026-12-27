#include "mgmt_client.h"
#include <ArduinoHttpClient.h>
#include <mbedtls/entropy_poll.h>
#include "config.h"

/** Fill `out` from the board's hardware random number generator. */
static bool hardwareRandom(uint8_t* out, size_t length) {
    size_t filled = 0;
    return mbedtls_hardware_poll(nullptr, out, length, &filled) == 0 && filled == length;
}

MgmtClient::MgmtClient(const char* host, int port, const char* wsPath, const char* hbPath,
                       const char* cmdPath, const char* authKey, bool useTls)
    : host(host), port(port), wsPath(wsPath), hbPath(hbPath), cmdPath(cmdPath),
      authKey(authKey), useTls(useTls),
      ws(useTls ? static_cast<Client&>(tlsTransport) : static_cast<Client&>(plainTransport),
         hardwareRandom, WS_RESPONSE_TIMEOUT_MS, WS_IDLE_TIMEOUT_MS) {
    ws.onText(
        [](void* context, const char* text, size_t) {
            static_cast<MgmtClient*>(context)->onMessage(text);
        },
        this);
}

bool MgmtClient::connectWs() {
    if (useTls && caCertificate != nullptr) {
        // Here rather than in setCaCertificate(): the TLS client looks up the
        // network interface when first used, so WiFi must be running.
        tlsTransport.setCACert(caCertificate);
    }
    clearCommands();
    WsRequest request = {host, (uint16_t)port, wsPath, "X-Auto-DJ-Key", authKey};
    if (ws.begin(request)) {
        while (ws.state() == WS_HANDSHAKE) {
            ws.poll();
            delay(1);
        }
    }
    if (!ws.isOpen()) {
        clearCommands();
        Serial.print("[WS] Not connected: ");
        Serial.print(ws.reason());
        Serial.print(", HTTP status ");
        Serial.println(ws.httpStatus());
    }
    return ws.isOpen();
}

void MgmtClient::poll() {
    bool wasOpen = ws.isOpen();  // a connection only ends inside ws.poll() or ws.begin()
    ws.poll();
    if (wasOpen && !ws.isOpen()) {
        clearCommands();
        Serial.print("[WS] Disconnected: ");
        Serial.println(ws.reason());
    }
}

void MgmtClient::clearCommands() {
    commandHead = 0;
    commandCount = 0;
}

void MgmtClient::send(const String& payload) {
    ws.sendText(payload.c_str(), payload.length());
}

void MgmtClient::onMessage(const String& raw) {
    ParsedCommand cmd = parseCommand(raw);
    if (cmd.valid) {
        if (commandCount < COMMAND_QUEUE_SIZE) {
            int tail = (commandHead + commandCount) % COMMAND_QUEUE_SIZE;
            commandQueue[tail].action = cmd.action;
            commandQueue[tail].id = cmd.id;
            commandCount++;
        }
        // If the queue is full, the oldest commands are still drained first; a
        // dropped command is at worst an un-acked no-op the orchestrator retries.
        return;
    }
    ParsedAckResult ack = parseAckResult(raw);
    if (ack.hasActive) {
        pendingActiveResult = true;
        pendingActive = ack.active;
    }
}

bool MgmtClient::takeCommand(CommandAction* action, String* id) {
    if (commandCount == 0) return false;
    *action = commandQueue[commandHead].action;
    *id = commandQueue[commandHead].id;
    commandHead = (commandHead + 1) % COMMAND_QUEUE_SIZE;
    commandCount--;
    return true;
}

bool MgmtClient::takeActiveResult(bool* active) {
    if (!pendingActiveResult) return false;
    *active = pendingActive;
    pendingActiveResult = false;
    return true;
}

bool MgmtClient::httpHeartbeat(const String& body) {
    // Per-call client (Giga R1 "destroy after each call" workaround).
    WiFiSSLClient ssl;
    WiFiClient plain;
    Client& transport = useTls ? (Client&)ssl : (Client&)plain;
    HttpClient http(transport, host, port);
    http.beginRequest();
    http.post(hbPath);
    http.sendHeader("Content-Type", "application/json");
    http.sendHeader("X-Auto-DJ-Key", authKey);
    http.sendHeader("Content-Length", body.length());
    http.beginBody();
    http.print(body);
    http.endRequest();
    int status = http.responseStatusCode();
    http.stop();
    return status == 200;
}
