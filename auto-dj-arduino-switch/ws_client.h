#ifndef WS_CLIENT_H
#define WS_CLIENT_H

#include <Arduino.h>
#include <Client.h>
#include "ws_protocol.h"

// WebSocket client over any Arduino Client: WiFiClient, WiFiSSLClient, a later
// EthernetClient, or a fake in the desktop tests. All protocol rules live in
// ws_protocol.h. (Not named WebSocketClient: ArduinoHttpClient has one.)

enum WsState {
    WS_CLOSED,
    WS_HANDSHAKE,  // connected, waiting for the upgrade response
    WS_OPEN,
    WS_CLOSING     // sent a close frame, waiting for the server's
};

/** Fill `out` with unpredictable bytes. Returns false if none are available. */
typedef bool (*WsRandomSource)(uint8_t* out, size_t length);

/** Receives a complete text message. `text` is NUL-terminated. */
typedef void (*WsTextHandler)(void* context, const char* text, size_t length);

class WsClient {
public:
    /**
     * `responseTimeoutMs` bounds the wait for the upgrade response, for the
     * server's half of a close, and for a blocked write to move. `idleTimeoutMs` drops an open connection that has
     * delivered nothing for that long, so it must exceed the server's ping
     * interval.
     */
    WsClient(Client& transport, WsRandomSource random, unsigned long responseTimeoutMs,
             unsigned long idleTimeoutMs);

    void onText(WsTextHandler handler, void* context);

    /**
     * Drop any current connection, connect the transport and send the upgrade
     * request. Blocks for as long as the transport's own connect() does, which
     * none of the timeouts here can interrupt. Returns false if that failed;
     * otherwise call poll() until isOpen().
     */
    bool begin(const WsRequest& request);

    /**
     * Send and receive whatever is ready, then check the timeouts. Does not wait
     * for data. Call it on every loop iteration.
     */
    void poll();

    /**
     * Send a text message. Returns false if the channel is not open or the
     * message does not fit in the output buffer. Nothing is kept across
     * connections, so a message lost in a drop is never repeated.
     */
    bool sendText(const char* text, size_t length);

    /** Start a normal close. poll() finishes it. */
    void close();

    WsState state() const { return current; }
    bool isOpen() const { return current == WS_OPEN; }

    /** Why the last connection ended or failed. Never contains credentials. */
    const char* reason() const { return lastReason; }

    /** HTTP status of the last upgrade response, or 0 if there was none. */
    int httpStatus() const { return lastHttpStatus; }

private:
    static const size_t OUTBOX_SIZE = WS_MAX_MESSAGE + WS_MAX_FRAME_HEADER;
    static const size_t MAX_READ_PER_POLL = 1024;

    void receive();
    void receiveHandshakeByte(uint8_t byte);
    void receiveFrameByte(uint8_t byte);
    void flushOutbox();
    bool sendFrame(WsOpcode opcode, const uint8_t* payload, size_t length);
    bool sendClose(uint16_t code);
    void checkTimeouts();
    void drop(const char* reason);

    Client& transport;
    WsRandomSource random;
    unsigned long responseTimeoutMs;
    unsigned long idleTimeoutMs;
    WsTextHandler textHandler;
    void* textContext;

    WsState current;
    const char* lastReason;
    int lastHttpStatus;
    unsigned long stateSinceMs;
    unsigned long lastReceivedMs;

    char head[WS_MAX_RESPONSE_HEAD + 1];
    size_t headLength;
    char expectedAccept[WS_ACCEPT_SIZE];
    WsDecoder decoder;

    uint8_t outbox[OUTBOX_SIZE];
    size_t outboxLength;
    size_t retryLength;  // length of a write that made no progress, or 0
    unsigned long blockedSinceMs;
};

#endif
