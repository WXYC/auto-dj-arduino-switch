#include "ws_protocol.h"
#include <stdio.h>
#include <string.h>

// ========== SHA-1 and base64 ==========

// SHA-1 is what RFC 6455 uses to show that the server understood the handshake.
// It is not a security measure here: TLS and the key header provide that.

static uint32_t rotateLeft(uint32_t value, int bits) {
    return (value << bits) | (value >> (32 - bits));
}

static void sha1Block(uint32_t state[5], const uint8_t block[64]) {
    uint32_t w[80];
    for (int i = 0; i < 16; i++) {
        w[i] = (uint32_t)block[4 * i] << 24 | (uint32_t)block[4 * i + 1] << 16 |
               (uint32_t)block[4 * i + 2] << 8 | (uint32_t)block[4 * i + 3];
    }
    for (int i = 16; i < 80; i++) {
        w[i] = rotateLeft(w[i - 3] ^ w[i - 8] ^ w[i - 14] ^ w[i - 16], 1);
    }

    uint32_t a = state[0], b = state[1], c = state[2], d = state[3], e = state[4];
    for (int i = 0; i < 80; i++) {
        uint32_t f, k;
        if (i < 20) {
            f = (b & c) | (~b & d);
            k = 0x5a827999;
        } else if (i < 40) {
            f = b ^ c ^ d;
            k = 0x6ed9eba1;
        } else if (i < 60) {
            f = (b & c) | (b & d) | (c & d);
            k = 0x8f1bbcdc;
        } else {
            f = b ^ c ^ d;
            k = 0xca62c1d6;
        }
        uint32_t next = rotateLeft(a, 5) + f + e + k + w[i];
        e = d;
        d = c;
        c = rotateLeft(b, 30);
        b = a;
        a = next;
    }
    state[0] += a;
    state[1] += b;
    state[2] += c;
    state[3] += d;
    state[4] += e;
}

/** SHA-1 of a message of at most 119 bytes, which pads to two blocks or fewer. */
static void sha1Short(const uint8_t* data, size_t length, uint8_t digest[20]) {
    uint8_t blocks[128] = {0};
    memcpy(blocks, data, length);
    blocks[length] = 0x80;
    size_t total = length + 9 <= 64 ? 64 : 128;
    uint32_t bits = (uint32_t)length * 8;
    for (int i = 0; i < 4; i++) {
        blocks[total - 1 - i] = (uint8_t)(bits >> (8 * i));
    }

    uint32_t state[5] = {0x67452301, 0xefcdab89, 0x98badcfe, 0x10325476, 0xc3d2e1f0};
    for (size_t at = 0; at < total; at += 64) {
        sha1Block(state, blocks + at);
    }
    for (int i = 0; i < 20; i++) {
        digest[i] = (uint8_t)(state[i / 4] >> (24 - 8 * (i % 4)));
    }
}

/** Base64 with padding. `out` needs 4 * ceil(length / 3) + 1 bytes. */
static void base64(const uint8_t* data, size_t length, char* out) {
    static const char ALPHABET[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
    for (size_t i = 0; i < length; i += 3) {
        size_t left = length - i;
        uint32_t group = (uint32_t)data[i] << 16;
        if (left > 1) {
            group |= (uint32_t)data[i + 1] << 8;
        }
        if (left > 2) {
            group |= data[i + 2];
        }
        *out++ = ALPHABET[group >> 18 & 63];
        *out++ = ALPHABET[group >> 12 & 63];
        *out++ = left > 1 ? ALPHABET[group >> 6 & 63] : '=';
        *out++ = left > 2 ? ALPHABET[group & 63] : '=';
    }
    *out = '\0';
}

// ========== Handshake ==========

void wsEncodeKey(const uint8_t nonce[WS_NONCE_SIZE], char key[WS_KEY_SIZE]) {
    base64(nonce, WS_NONCE_SIZE, key);
}

void wsComputeAccept(const char* key, char accept[WS_ACCEPT_SIZE]) {
    char joined[WS_KEY_SIZE + 36];
    int length = snprintf(joined, sizeof(joined), "%.24s258EAFA5-E914-47DA-95CA-C5AB0DC85B11", key);
    uint8_t digest[20];
    sha1Short(reinterpret_cast<const uint8_t*>(joined), (size_t)length, digest);
    base64(digest, sizeof(digest), accept);
}

size_t wsBuildRequest(const WsRequest& request, const char* key, char* out, size_t capacity) {
    char port[8] = "";
    if (request.port != 80 && request.port != 443) {
        snprintf(port, sizeof(port), ":%u", (unsigned)request.port);
    }
    bool auth = request.authHeader != nullptr;
    int length = snprintf(out, capacity,
                          "GET %s HTTP/1.1\r\n"
                          "Host: %s%s\r\n"
                          "Upgrade: websocket\r\n"
                          "Connection: Upgrade\r\n"
                          "Sec-WebSocket-Key: %s\r\n"
                          "Sec-WebSocket-Version: 13\r\n"
                          "%s%s%s%s"
                          "\r\n",
                          request.path, request.host, port, key, auth ? request.authHeader : "",
                          auth ? ": " : "", auth ? request.authValue : "", auth ? "\r\n" : "");
    return length > 0 && (size_t)length < capacity ? (size_t)length : 0;
}

int wsResponseStatus(const char* head) {
    static const char VERSION[] = "HTTP/1.1 ";
    const size_t versionLength = sizeof(VERSION) - 1;
    if (strncmp(head, VERSION, versionLength) != 0) {
        return 0;
    }
    int status = 0;
    const char* digits = head + versionLength;
    for (int i = 0; i < 3; i++) {
        if (digits[i] < '0' || digits[i] > '9') {
            return 0;
        }
        status = status * 10 + (digits[i] - '0');
    }
    return digits[3] == ' ' || digits[3] == '\r' ? status : 0;
}

/** Part of a header line, without surrounding spaces and tabs. */
struct Span {
    const char* start;
    size_t length;
};

static Span trimmed(const char* start, const char* end) {
    while (start < end && (*start == ' ' || *start == '\t')) {
        start++;
    }
    while (end > start && (end[-1] == ' ' || end[-1] == '\t')) {
        end--;
    }
    Span span = {start, (size_t)(end - start)};
    return span;
}

static char lower(char c) {
    return c >= 'A' && c <= 'Z' ? (char)(c - 'A' + 'a') : c;
}

/** Case-insensitive comparison with a lower-case word. */
static bool isWord(Span span, const char* word) {
    if (span.length != strlen(word)) {
        return false;
    }
    for (size_t i = 0; i < span.length; i++) {
        if (lower(span.start[i]) != word[i]) {
            return false;
        }
    }
    return true;
}

/** Whether a comma-separated header value contains a lower-case word. */
static bool listContains(Span list, const char* word) {
    const char* end = list.start + list.length;
    const char* item = list.start;
    for (const char* at = list.start; at <= end; at++) {
        if (at == end || *at == ',') {
            if (isWord(trimmed(item, at), word)) {
                return true;
            }
            item = at + 1;
        }
    }
    return false;
}

bool wsResponseAccepts(const char* head, const char* expectedAccept) {
    if (wsResponseStatus(head) != 101) {
        return false;
    }
    bool upgrade = false;
    bool connection = false;
    bool accept = false;
    const char* line = strstr(head, "\r\n");
    while (line != nullptr) {
        line += 2;
        const char* end = strstr(line, "\r\n");
        if (end == nullptr || end == line) {
            break;  // the blank line that ends the head
        }
        const char* colon = static_cast<const char*>(memchr(line, ':', (size_t)(end - line)));
        if (colon == nullptr) {
            return false;
        }
        Span name = {line, (size_t)(colon - line)};
        Span value = trimmed(colon + 1, end);
        if (isWord(name, "upgrade")) {
            upgrade = isWord(value, "websocket");
        } else if (isWord(name, "connection")) {
            connection = connection || listContains(value, "upgrade");
        } else if (isWord(name, "sec-websocket-accept")) {
            accept = value.length == strlen(expectedAccept) &&
                     memcmp(value.start, expectedAccept, value.length) == 0;
            if (!accept) {
                return false;
            }
        } else if (isWord(name, "sec-websocket-extensions") || isWord(name, "sec-websocket-protocol")) {
            return false;
        }
        line = end;
    }
    return upgrade && connection && accept;
}

// ========== Encoding ==========

size_t wsEncodeFrame(WsOpcode opcode, const uint8_t* payload, size_t length,
                     const uint8_t mask[WS_MASK_SIZE], uint8_t* out, size_t capacity) {
    int lengthBytes = length <= 125 ? 0 : length <= 0xffff ? 2 : 8;
    size_t header = 2 + (size_t)lengthBytes + WS_MASK_SIZE;
    if (capacity < header || capacity - header < length) {
        return 0;
    }
    *out++ = (uint8_t)(0x80 | opcode);
    *out++ = (uint8_t)(0x80 | (lengthBytes == 0 ? length : lengthBytes == 2 ? 126 : 127));
    for (int i = lengthBytes - 1; i >= 0; i--) {
        *out++ = (uint8_t)((uint64_t)length >> (8 * i));
    }
    memcpy(out, mask, WS_MASK_SIZE);
    out += WS_MASK_SIZE;
    for (size_t i = 0; i < length; i++) {
        out[i] = payload[i] ^ mask[i % WS_MASK_SIZE];
    }
    return header + length;
}

// ========== UTF-8 ==========

bool wsIsUtf8(const uint8_t* data, size_t length) {
    size_t i = 0;
    while (i < length) {
        uint8_t first = data[i++];
        if (first < 0x80) {
            continue;
        }
        // Limits on the second byte exclude overlong forms, surrogates and
        // values above U+10FFFF. Later bytes only need to be continuations.
        int more;
        uint8_t low = 0x80, high = 0xbf;
        if (first >= 0xc2 && first <= 0xdf) {
            more = 1;
        } else if (first >= 0xe0 && first <= 0xef) {
            more = 2;
            if (first == 0xe0) {
                low = 0xa0;
            } else if (first == 0xed) {
                high = 0x9f;
            }
        } else if (first >= 0xf0 && first <= 0xf4) {
            more = 3;
            if (first == 0xf0) {
                low = 0x90;
            } else if (first == 0xf4) {
                high = 0x8f;
            }
        } else {
            return false;
        }
        for (; more > 0; more--) {
            if (i >= length || data[i] < low || data[i] > high) {
                return false;
            }
            i++;
            low = 0x80;
            high = 0xbf;
        }
    }
    return true;
}

// ========== Decoding ==========

void WsDecoder::reset() {
    step = STEP_OPCODE;
    fin = false;
    opcode = 0;
    lengthBytes = 0;
    lengthBytesLeft = 0;
    frameLeft = 0;
    inMessage = false;
    messageLength = 0;
    controlLength = 0;
    message[0] = 0;
    eventPayload = message;
    eventLength = 0;
    code = 0;
}

WsEvent WsDecoder::fail(uint16_t closeCode) {
    step = STEP_FAILED;
    code = closeCode;
    return WS_EVENT_ERROR;
}

WsEvent WsDecoder::push(uint8_t byte) {
    switch (step) {
        case STEP_OPCODE:
            fin = (byte & 0x80) != 0;
            opcode = byte & 0x0f;
            if ((byte & 0x70) != 0) {
                return fail(WS_CLOSE_PROTOCOL_ERROR);  // reserved bits need an extension
            }
            switch (opcode) {
                case WS_OP_CONTINUATION:
                    if (!inMessage) {
                        return fail(WS_CLOSE_PROTOCOL_ERROR);
                    }
                    break;
                case WS_OP_TEXT:
                    if (inMessage) {
                        return fail(WS_CLOSE_PROTOCOL_ERROR);
                    }
                    inMessage = true;
                    messageLength = 0;
                    break;
                case WS_OP_BINARY:
                    return fail(inMessage ? WS_CLOSE_PROTOCOL_ERROR : WS_CLOSE_UNSUPPORTED_DATA);
                case WS_OP_CLOSE:
                case WS_OP_PING:
                case WS_OP_PONG:
                    if (!fin) {
                        return fail(WS_CLOSE_PROTOCOL_ERROR);
                    }
                    controlLength = 0;
                    break;
                default:
                    return fail(WS_CLOSE_PROTOCOL_ERROR);
            }
            step = STEP_LENGTH;
            return WS_EVENT_NONE;

        case STEP_LENGTH: {
            uint8_t length = byte & 0x7f;
            if ((byte & 0x80) != 0 || (isControl() && length > WS_MAX_CONTROL_PAYLOAD)) {
                return fail(WS_CLOSE_PROTOCOL_ERROR);  // servers must not mask
            }
            if (length < 126) {
                frameLeft = length;
                return startPayload();
            }
            lengthBytes = length == 126 ? 2 : 8;
            lengthBytesLeft = lengthBytes;
            frameLeft = 0;
            step = STEP_LONG_LENGTH;
            return WS_EVENT_NONE;
        }

        case STEP_LONG_LENGTH:
            frameLeft = frameLeft << 8 | byte;
            if (--lengthBytesLeft > 0) {
                return WS_EVENT_NONE;
            }
            // The shortest form is mandatory, and the top bit must be clear.
            if (frameLeft <= (lengthBytes == 2 ? 125u : 0xffffu) || (frameLeft >> 63) != 0) {
                return fail(WS_CLOSE_PROTOCOL_ERROR);
            }
            return startPayload();

        case STEP_PAYLOAD:
            if (isControl()) {
                control[controlLength++] = byte;
            } else {
                message[messageLength++] = byte;
            }
            return --frameLeft == 0 ? finishFrame() : WS_EVENT_NONE;

        case STEP_FAILED:
        default:
            return WS_EVENT_ERROR;
    }
}

WsEvent WsDecoder::startPayload() {
    if (!isControl() && frameLeft > WS_MAX_MESSAGE - messageLength) {
        return fail(WS_CLOSE_TOO_BIG);
    }
    step = STEP_PAYLOAD;
    return frameLeft == 0 ? finishFrame() : WS_EVENT_NONE;
}

WsEvent WsDecoder::finishFrame() {
    step = STEP_OPCODE;
    if (isControl()) {
        control[controlLength] = 0;
        eventPayload = control;
        eventLength = controlLength;
        if (opcode == WS_OP_CLOSE) {
            return finishClose();
        }
        return opcode == WS_OP_PING ? WS_EVENT_PING : WS_EVENT_PONG;
    }
    if (!fin) {
        return WS_EVENT_NONE;
    }
    inMessage = false;
    if (!wsIsUtf8(message, messageLength)) {
        return fail(WS_CLOSE_INVALID_TEXT);
    }
    message[messageLength] = 0;
    eventPayload = message;
    eventLength = messageLength;
    return WS_EVENT_TEXT;
}

WsEvent WsDecoder::finishClose() {
    if (controlLength == 0) {
        code = WS_CLOSE_NO_STATUS;
        return WS_EVENT_CLOSE;
    }
    if (controlLength == 1) {
        return fail(WS_CLOSE_PROTOCOL_ERROR);
    }
    uint16_t received = (uint16_t)(control[0] << 8 | control[1]);
    // 1004 to 1006 and 1015 are reserved for local use (RFC 6455 section 7.4).
    bool standard = received >= 1000 && received <= 1014 && !(received >= 1004 && received <= 1006);
    bool registered = received >= 3000 && received <= 4999;
    if (!standard && !registered) {
        return fail(WS_CLOSE_PROTOCOL_ERROR);
    }
    if (!wsIsUtf8(control + 2, controlLength - 2)) {
        return fail(WS_CLOSE_INVALID_TEXT);
    }
    code = received;
    return WS_EVENT_CLOSE;
}
