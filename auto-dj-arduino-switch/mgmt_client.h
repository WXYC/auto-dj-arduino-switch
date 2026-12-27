#ifndef MGMT_CLIENT_H
#define MGMT_CLIENT_H

#include <Arduino.h>
#include "state_machine.h"
#include "mgmt_protocol.h"
#include "ws_client.h"
#include <WiFi.h>
#include <WiFiSSLClient.h>

// I/O wrapper for the orchestrator management channel. All JSON assembly/parsing
// lives in mgmt_protocol and the WebSocket client in ws_client (both
// desktop-tested); this class joins them to the board's WiFi, TLS and random
// number generator, and holds the unused HTTP fallback.

class MgmtClient {
public:
    MgmtClient(const char* host, int port, const char* wsPath, const char* hbPath,
               const char* cmdPath, const char* authKey, bool useTls);

    /** Register the message callback once (before the first connectWs). */
    void setUp();

    /**
     * Use this PEM CA certificate to check the server when TLS is on, instead of
     * the certificates stored on the board. `pem` must stay valid. Certificate
     * checking is always on, so without a matching CA the connection fails.
     */
    void setCaCertificate(const char* pem) { caCertificate = pem; }

    /**
     * Open the WebSocket. Returns true on success. Safe to call repeatedly.
     *
     * Blocks while the transport connects, then for about WS_RESPONSE_TIMEOUT_MS
     * for the upgrade response. The first part has no limit of ours: with TLS on,
     * the board package can retry a stalled TLS handshake forever, which hangs
     * loop().
     */
    bool connectWs();

    /** Pump the WebSocket receive loop. Call every loop iteration. */
    void poll();

    bool channelUp() const { return ws.isOpen(); }

    /** Send a pre-assembled JSON frame over the WebSocket. */
    void send(const String& payload);

    /**
     * Take a command parsed since the last call. Returns true and fills action/id
     * if one is pending. The channel is then up: commands are discarded when
     * their connection ends, because the orchestrator resends unacked ones.
     */
    bool takeCommand(CommandAction* action, String* id);

    /** Take an orchestrator-reported active flag (from a button_toggle ack). */
    bool takeActiveResult(bool* active);

    /** HTTP fallback (WiFi): POST a heartbeat body. Returns true on 200. */
    bool httpHeartbeat(const String& body);

private:
    void onMessage(const String& raw);
    void clearCommands();

    const char* host;
    int port;
    const char* wsPath;
    const char* hbPath;
    const char* cmdPath;
    const char* authKey;
    bool useTls;

    const char* caCertificate = nullptr;

    WiFiClient plainTransport;
    WiFiSSLClient tlsTransport;
    WsClient ws;
    bool wasOpen = false;

    // FIFO command inbox: ws.poll() can dispatch several frames in one call (e.g.
    // after a reconnect), so a single slot would drop all but the last command.
    static const int COMMAND_QUEUE_SIZE = 8;
    struct PendingCommand {
        CommandAction action;
        String id;
    };
    PendingCommand commandQueue[COMMAND_QUEUE_SIZE];
    int commandHead = 0;
    int commandCount = 0;

    // Latest active flag is single-slot — only the most recent matters for the LED.
    bool pendingActiveResult = false;
    bool pendingActive = false;
};

#endif
