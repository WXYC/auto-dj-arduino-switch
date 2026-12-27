#include "ws_client.h"
#include <string.h>

WsClient::WsClient(Client& transport, WsRandomSource random, unsigned long responseTimeoutMs,
                   unsigned long idleTimeoutMs)
    : transport(transport), random(random), responseTimeoutMs(responseTimeoutMs),
      idleTimeoutMs(idleTimeoutMs), textHandler(nullptr), textContext(nullptr),
      current(WS_CLOSED), lastReason("not connected"), lastHttpStatus(0), stateSinceMs(0),
      lastReceivedMs(0), headLength(0), outboxLength(0), retryLength(0),
      blockedSinceMs(0) {
    expectedAccept[0] = '\0';
}

void WsClient::onText(WsTextHandler handler, void* context) {
    textHandler = handler;
    textContext = context;
}

bool WsClient::begin(const WsRequest& request) {
    drop("reconnecting");
    lastHttpStatus = 0;
    headLength = 0;
    decoder.reset();

    uint8_t nonce[WS_NONCE_SIZE];
    if (!random(nonce, sizeof(nonce))) {
        drop("no random numbers");
        return false;
    }
    char key[WS_KEY_SIZE];
    wsEncodeKey(nonce, key);
    wsComputeAccept(key, expectedAccept);

    size_t length = wsBuildRequest(request, key, reinterpret_cast<char*>(outbox), sizeof(outbox));
    if (length == 0) {
        drop("upgrade request too long");
        return false;
    }
    if (!transport.connect(request.host, request.port)) {
        transport.stop();
        drop("connection failed");
        return false;
    }
    outboxLength = length;
    current = WS_HANDSHAKE;
    stateSinceMs = millis();
    flushOutbox();
    return true;
}

void WsClient::poll() {
    if (current == WS_CLOSED) {
        return;
    }
    flushOutbox();
    receive();
    checkTimeouts();
}

void WsClient::receive() {
    uint8_t chunk[128];
    size_t budget = MAX_READ_PER_POLL;
    while (budget > 0 && current != WS_CLOSED && transport.available() > 0) {
        int count = transport.read(chunk, sizeof(chunk) < budget ? sizeof(chunk) : budget);
        if (count <= 0) {
            break;
        }
        budget -= (size_t)count;
        lastReceivedMs = millis();
        for (int i = 0; i < count && current != WS_CLOSED; i++) {
            if (current == WS_HANDSHAKE) {
                receiveHandshakeByte(chunk[i]);
            } else {
                receiveFrameByte(chunk[i]);
            }
        }
    }
    if (current != WS_CLOSED && transport.available() <= 0 && !transport.connected()) {
        drop("connection lost");
    }
}

void WsClient::receiveHandshakeByte(uint8_t byte) {
    if (headLength >= WS_MAX_RESPONSE_HEAD || byte == 0) {
        drop("bad upgrade response");
        return;
    }
    head[headLength++] = (char)byte;
    head[headLength] = '\0';
    if (headLength < 4 || memcmp(head + headLength - 4, "\r\n\r\n", 4) != 0) {
        return;
    }
    lastHttpStatus = wsResponseStatus(head);
    if (!wsResponseAccepts(head, expectedAccept)) {
        drop("upgrade refused");
        return;
    }
    current = WS_OPEN;
    stateSinceMs = millis();
    lastReason = "open";
}

void WsClient::receiveFrameByte(uint8_t byte) {
    switch (decoder.push(byte)) {
        case WS_EVENT_NONE:
        case WS_EVENT_PONG:
            break;
        case WS_EVENT_TEXT:
            if (current == WS_OPEN && textHandler != nullptr) {
                textHandler(textContext, decoder.payload(), decoder.payloadLength());
            }
            break;
        case WS_EVENT_PING:
            if (current == WS_OPEN &&
                !sendFrame(WS_OP_PONG, reinterpret_cast<const uint8_t*>(decoder.payload()),
                           decoder.payloadLength())) {
                drop("cannot answer a ping");
            }
            break;
        case WS_EVENT_CLOSE:
            if (current == WS_OPEN) {
                sendClose(decoder.closeCode());
            }
            drop("closed");
            break;
        case WS_EVENT_ERROR:
            if (current == WS_OPEN) {
                sendClose(decoder.closeCode());
            }
            drop("protocol error");
            break;
    }
}

bool WsClient::sendText(const char* text, size_t length) {
    return current == WS_OPEN &&
           sendFrame(WS_OP_TEXT, reinterpret_cast<const uint8_t*>(text), length);
}

void WsClient::close() {
    if (current != WS_OPEN) {
        drop("closed");
        return;
    }
    if (!sendClose(WS_CLOSE_NORMAL)) {
        drop("closed");
        return;
    }
    current = WS_CLOSING;
    stateSinceMs = millis();
}

bool WsClient::sendClose(uint16_t code) {
    uint8_t payload[2] = {(uint8_t)(code >> 8), (uint8_t)code};
    return sendFrame(WS_OP_CLOSE, payload, code == WS_CLOSE_NO_STATUS ? 0 : sizeof(payload));
}

bool WsClient::sendFrame(WsOpcode opcode, const uint8_t* payload, size_t length) {
    uint8_t mask[WS_MASK_SIZE];
    if (!random(mask, sizeof(mask))) {
        return false;
    }
    size_t added = wsEncodeFrame(opcode, payload, length, mask, outbox + outboxLength,
                                 sizeof(outbox) - outboxLength);
    if (added == 0) {
        return false;
    }
    outboxLength += added;
    flushOutbox();
    return true;
}

void WsClient::flushOutbox() {
    while (outboxLength > 0) {
        // After a blocked write, Mbed TLS expects the same length again. A longer
        // one would be reported as sent although only the first part was.
        size_t length = retryLength > 0 ? retryLength : outboxLength;
        size_t written = transport.write(outbox, length);
        if (written == 0) {
            if (retryLength == 0) {
                blockedSinceMs = millis();
            }
            retryLength = length;
            return;
        }
        retryLength = 0;
        outboxLength -= written;
        memmove(outbox, outbox + written, outboxLength);
    }
}

void WsClient::checkTimeouts() {
    unsigned long now = millis();
    if (current == WS_CLOSED) {
        return;
    }
    if (retryLength > 0 && now - blockedSinceMs >= responseTimeoutMs) {
        drop("cannot send");
    } else if (current == WS_HANDSHAKE && now - stateSinceMs >= responseTimeoutMs) {
        drop("upgrade timed out");
    } else if (current == WS_CLOSING && now - stateSinceMs >= responseTimeoutMs) {
        drop("closed");
    } else if (current == WS_OPEN && now - lastReceivedMs >= idleTimeoutMs) {
        drop("server went silent");
    }
}

void WsClient::drop(const char* reason) {
    if (current != WS_CLOSED) {
        transport.stop();
    }
    current = WS_CLOSED;
    lastReason = reason;
    outboxLength = 0;
    retryLength = 0;
}
