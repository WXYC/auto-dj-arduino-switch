#ifndef WS_PROTOCOL_H
#define WS_PROTOCOL_H

#include <stddef.h>
#include <stdint.h>

// Pure WebSocket client protocol (RFC 6455): handshake text, frame encoding and
// frame decoding. No sockets, clock, randomness or heap, so all of it is tested
// on desktop. ws_client.h drives it over an Arduino Client.

// ========== Limits ==========

/** Largest message accepted from the server, after joining its fragments. */
static const size_t WS_MAX_MESSAGE = 2048;
/** Largest response head (status line and headers) accepted in the handshake. */
static const size_t WS_MAX_RESPONSE_HEAD = 2048;
/** Control frame payload limit set by RFC 6455 section 5.5. */
static const size_t WS_MAX_CONTROL_PAYLOAD = 125;
/** Largest header a client frame can have: 2 bytes, a 64-bit length and a mask. */
static const size_t WS_MAX_FRAME_HEADER = 14;

static const size_t WS_NONCE_SIZE = 16;
static const size_t WS_MASK_SIZE = 4;
/** Buffer size for a base64 Sec-WebSocket-Key, including the terminator. */
static const size_t WS_KEY_SIZE = 25;
/** Buffer size for a base64 Sec-WebSocket-Accept, including the terminator. */
static const size_t WS_ACCEPT_SIZE = 29;

// ========== Handshake ==========

/** Encode a random nonce as the Sec-WebSocket-Key header value. */
void wsEncodeKey(const uint8_t nonce[WS_NONCE_SIZE], char key[WS_KEY_SIZE]);

/** Compute the Sec-WebSocket-Accept value a server must return for `key`. */
void wsComputeAccept(const char* key, char accept[WS_ACCEPT_SIZE]);

/** What the upgrade request asks for. The authentication header is optional. */
struct WsRequest {
    const char* host;
    uint16_t port;
    const char* path;
    const char* authHeader;  // header name, or nullptr for none
    const char* authValue;
};

/**
 * Write the HTTP upgrade request into `out`. Returns its length, or 0 if it does
 * not fit. The port is left out of Host when it is 80 or 443.
 */
size_t wsBuildRequest(const WsRequest& request, const char* key, char* out, size_t capacity);

/** The HTTP status code of a response head, or 0 if it is not HTTP/1.1. */
int wsResponseStatus(const char* head);

/**
 * Whether a complete response head (NUL-terminated, ending in a blank line)
 * accepts the upgrade: status 101, Upgrade and Connection present, the expected
 * accept value, and no extension or subprotocol, since none is requested.
 */
bool wsResponseAccepts(const char* head, const char* expectedAccept);

// ========== Frames ==========

enum WsOpcode {
    WS_OP_CONTINUATION = 0x0,
    WS_OP_TEXT = 0x1,
    WS_OP_BINARY = 0x2,
    WS_OP_CLOSE = 0x8,
    WS_OP_PING = 0x9,
    WS_OP_PONG = 0xA
};

enum WsCloseCode {
    WS_CLOSE_NORMAL = 1000,
    WS_CLOSE_PROTOCOL_ERROR = 1002,
    WS_CLOSE_UNSUPPORTED_DATA = 1003,
    WS_CLOSE_NO_STATUS = 1005,  // never sent: the peer's close had no code
    WS_CLOSE_INVALID_TEXT = 1007,
    WS_CLOSE_TOO_BIG = 1009
};

/**
 * Write one unfragmented, masked client frame into `out`. Returns its length, or
 * 0 if it does not fit. `mask` must be freshly random for every frame.
 */
size_t wsEncodeFrame(WsOpcode opcode, const uint8_t* payload, size_t length,
                     const uint8_t mask[WS_MASK_SIZE], uint8_t* out, size_t capacity);

/** Whether `data` is well-formed UTF-8. */
bool wsIsUtf8(const uint8_t* data, size_t length);

enum WsEvent {
    WS_EVENT_NONE,   // more bytes needed
    WS_EVENT_TEXT,   // a complete text message is in payload()
    WS_EVENT_PING,   // payload() must be echoed in a pong
    WS_EVENT_PONG,
    WS_EVENT_CLOSE,  // the server's status is in closeCode()
    WS_EVENT_ERROR   // fail the connection with closeCode(); no more input is read
};

/**
 * Incremental decoder for server frames. Feed it one byte at a time, split
 * however the network splits them. Joins fragments, accepts control frames
 * between them, and never stores more than WS_MAX_MESSAGE bytes.
 */
class WsDecoder {
public:
    WsDecoder() { reset(); }

    /** Forget everything, ready for a new connection. */
    void reset();

    /** Take one byte. payload() stays valid until the next call. */
    WsEvent push(uint8_t byte);

    /** Payload of the last event, always NUL-terminated. */
    const char* payload() const { return reinterpret_cast<const char*>(eventPayload); }
    size_t payloadLength() const { return eventLength; }

    /** Status to close with (after ERROR) or the server's status (after CLOSE). */
    uint16_t closeCode() const { return code; }

private:
    enum Step { STEP_OPCODE, STEP_LENGTH, STEP_LONG_LENGTH, STEP_PAYLOAD, STEP_FAILED };

    bool isControl() const { return (opcode & 0x8) != 0; }
    WsEvent fail(uint16_t closeCode);
    WsEvent startPayload();
    WsEvent finishFrame();
    WsEvent finishClose();

    Step step;
    bool fin;
    uint8_t opcode;
    uint8_t lengthBytes;      // size of the extended length field: 2 or 8
    uint8_t lengthBytesLeft;
    uint64_t frameLeft;       // payload bytes still to come in this frame

    bool inMessage;           // between a first fragment and its last
    uint8_t message[WS_MAX_MESSAGE + 1];
    size_t messageLength;
    uint8_t control[WS_MAX_CONTROL_PAYLOAD + 1];
    size_t controlLength;

    const uint8_t* eventPayload;
    size_t eventLength;
    uint16_t code;
};

#endif
