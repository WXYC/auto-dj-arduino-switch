#include <gtest/gtest.h>
#include <cstring>
#include <string>
#include <vector>
#include "ws_protocol.h"

typedef std::vector<uint8_t> Bytes;

namespace {

Bytes operator+(Bytes a, const Bytes& b) {
    a.insert(a.end(), b.begin(), b.end());
    return a;
}

Bytes text(const std::string& s) { return Bytes(s.begin(), s.end()); }

/** Feed bytes until one produces an event, which must be the last byte. */
WsEvent feed(WsDecoder& decoder, const Bytes& bytes) {
    WsEvent event = WS_EVENT_NONE;
    for (size_t i = 0; i < bytes.size(); i++) {
        event = decoder.push(bytes[i]);
        if (event != WS_EVENT_NONE) {
            EXPECT_EQ(i, bytes.size() - 1) << "event before the end of the input";
            break;
        }
    }
    return event;
}

std::string payloadOf(const WsDecoder& decoder) {
    return std::string(decoder.payload(), decoder.payloadLength());
}

Bytes encode(WsOpcode opcode, const Bytes& payload, const Bytes& mask, size_t capacity = 100000) {
    Bytes out(capacity);
    out.resize(wsEncodeFrame(opcode, payload.data(), payload.size(), mask.data(), out.data(), capacity));
    return out;
}

const Bytes RFC_MASK = {0x37, 0xfa, 0x21, 0x3d};
const char RFC_KEY[] = "dGhlIHNhbXBsZSBub25jZQ==";
const char RFC_ACCEPT[] = "s3pPLMBiTxaQ9kYGzzhZRbK+xOo=";

}  // namespace

// ========== Handshake ==========

// RFC 6455 section 1.3 gives the nonce "the sample nonce", its key and accept value.
TEST(WsHandshake, EncodesTheRfcNonce) {
    char key[WS_KEY_SIZE];
    wsEncodeKey(reinterpret_cast<const uint8_t*>("the sample nonce"), key);
    EXPECT_STREQ(key, RFC_KEY);
}

TEST(WsHandshake, ComputesTheRfcAcceptValue) {
    char accept[WS_ACCEPT_SIZE];
    wsComputeAccept(RFC_KEY, accept);
    EXPECT_STREQ(accept, RFC_ACCEPT);
}

TEST(WsHandshake, BuildsTheUpgradeRequest) {
    WsRequest request = {"orchestrator.example", 8090, "/ws", "X-Auto-DJ-Key", "test-key"};
    char out[512];
    size_t length = wsBuildRequest(request, RFC_KEY, out, sizeof(out));
    EXPECT_EQ(std::string(out, length),
              "GET /ws HTTP/1.1\r\n"
              "Host: orchestrator.example:8090\r\n"
              "Upgrade: websocket\r\n"
              "Connection: Upgrade\r\n"
              "Sec-WebSocket-Key: dGhlIHNhbXBsZSBub25jZQ==\r\n"
              "Sec-WebSocket-Version: 13\r\n"
              "X-Auto-DJ-Key: test-key\r\n"
              "\r\n");
}

TEST(WsHandshake, OmitsDefaultPortsAndAMissingAuthHeader) {
    char out[512];
    for (uint16_t port : {80, 443}) {
        WsRequest request = {"orchestrator.example", port, "/", nullptr, nullptr};
        std::string built(out, wsBuildRequest(request, RFC_KEY, out, sizeof(out)));
        EXPECT_NE(built.find("Host: orchestrator.example\r\n"), std::string::npos);
        EXPECT_EQ(built.find("X-Auto-DJ-Key"), std::string::npos);
    }
}

TEST(WsHandshake, RefusesARequestThatDoesNotFit) {
    WsRequest request = {"orchestrator.example", 8090, "/ws", "X-Auto-DJ-Key", "test-key"};
    char out[512];
    size_t length = wsBuildRequest(request, RFC_KEY, out, sizeof(out));
    EXPECT_EQ(wsBuildRequest(request, RFC_KEY, out, length), 0u);  // no room for the terminator
    EXPECT_EQ(wsBuildRequest(request, RFC_KEY, out, length + 1), length);
}

struct ResponseCase {
    const char* name;
    std::string head;
    int status;
    bool accepted;
};

class WsResponse : public ::testing::TestWithParam<ResponseCase> {};

TEST_P(WsResponse, IsChecked) {
    EXPECT_EQ(wsResponseStatus(GetParam().head.c_str()), GetParam().status);
    EXPECT_EQ(wsResponseAccepts(GetParam().head.c_str(), RFC_ACCEPT), GetParam().accepted);
}

static const std::string OK_101 = "HTTP/1.1 101 Switching Protocols\r\n";
static const std::string UPGRADE = "Upgrade: websocket\r\n";
static const std::string CONNECTION = "Connection: Upgrade\r\n";
static const std::string ACCEPT = std::string("Sec-WebSocket-Accept: ") + RFC_ACCEPT + "\r\n";

INSTANTIATE_TEST_SUITE_P(
    Heads, WsResponse,
    ::testing::Values(
        ResponseCase{"Valid", OK_101 + UPGRADE + CONNECTION + ACCEPT + "\r\n", 101, true},
        ResponseCase{"MixedCaseAndSpacing",
                     "HTTP/1.1 101\r\nUPGRADE:WebSocket\r\nconnection: keep-alive , upgrade \r\n"
                     "sec-websocket-accept:\t" + std::string(RFC_ACCEPT) + "  \r\nServer: x\r\n\r\n",
                     101, true},
        ResponseCase{"Unauthorized", "HTTP/1.1 401 Unauthorized\r\n\r\n", 401, false},
        ResponseCase{"NotHttp", "SSH-2.0-OpenSSH\r\n\r\n", 0, false},
        ResponseCase{"LongStatus", "HTTP/1.1 1010 No\r\n" + UPGRADE + CONNECTION + ACCEPT + "\r\n", 0, false},
        ResponseCase{"MissingUpgrade", OK_101 + CONNECTION + ACCEPT + "\r\n", 101, false},
        ResponseCase{"MissingConnection", OK_101 + UPGRADE + ACCEPT + "\r\n", 101, false},
        ResponseCase{"ConnectionTokenIsOnlyAPrefix",
                     OK_101 + UPGRADE + "Connection: upgraded\r\n" + ACCEPT + "\r\n", 101, false},
        ResponseCase{"MissingAccept", OK_101 + UPGRADE + CONNECTION + "\r\n", 101, false},
        ResponseCase{"WrongAccept",
                     OK_101 + UPGRADE + CONNECTION + "Sec-WebSocket-Accept: AAAAAAAAAAAAAAAAAAAAAAAAAAA=\r\n\r\n",
                     101, false},
        ResponseCase{"AcceptIsCaseSensitive",
                     OK_101 + UPGRADE + CONNECTION + "Sec-WebSocket-Accept: S3PPLMBITXAQ9KYGZZHZRBK+XOO=\r\n\r\n",
                     101, false},
        ResponseCase{"UnrequestedExtension",
                     OK_101 + UPGRADE + CONNECTION + ACCEPT + "Sec-WebSocket-Extensions: permessage-deflate\r\n\r\n",
                     101, false},
        ResponseCase{"UnrequestedSubprotocol",
                     OK_101 + UPGRADE + CONNECTION + ACCEPT + "Sec-WebSocket-Protocol: chat\r\n\r\n", 101, false}),
    [](const ::testing::TestParamInfo<ResponseCase>& info) { return info.param.name; });

// ========== Encoding ==========

// RFC 6455 section 5.7: a single-frame masked text message.
TEST(WsEncode, MatchesTheRfcMaskedHello) {
    EXPECT_EQ(encode(WS_OP_TEXT, text("Hello"), RFC_MASK),
              (Bytes{0x81, 0x85, 0x37, 0xfa, 0x21, 0x3d, 0x7f, 0x9f, 0x4d, 0x51, 0x58}));
}

// RFC 6455 section 5.7: a masked pong carrying "Hello".
TEST(WsEncode, MatchesTheRfcMaskedPong) {
    EXPECT_EQ(encode(WS_OP_PONG, text("Hello"), RFC_MASK),
              (Bytes{0x8a, 0x85, 0x37, 0xfa, 0x21, 0x3d, 0x7f, 0x9f, 0x4d, 0x51, 0x58}));
}

struct LengthCase {
    size_t length;
    Bytes header;
};

class WsEncodeLength : public ::testing::TestWithParam<LengthCase> {};

TEST_P(WsEncodeLength, UsesTheShortestForm) {
    Bytes payload(GetParam().length, 'x');
    Bytes zeroMask(WS_MASK_SIZE, 0);
    EXPECT_EQ(encode(WS_OP_TEXT, payload, zeroMask), GetParam().header + zeroMask + payload);
}

INSTANTIATE_TEST_SUITE_P(Boundaries, WsEncodeLength,
                         ::testing::Values(LengthCase{0, {0x81, 0x80}}, LengthCase{125, {0x81, 0xfd}},
                                           LengthCase{126, {0x81, 0xfe, 0x00, 0x7e}},
                                           LengthCase{65535, {0x81, 0xfe, 0xff, 0xff}},
                                           LengthCase{65536, {0x81, 0xff, 0, 0, 0, 0, 0, 1, 0, 0}}));

TEST(WsEncode, RefusesAFrameThatDoesNotFit) {
    EXPECT_EQ(encode(WS_OP_TEXT, text("Hello"), RFC_MASK, 10).size(), 0u);
    EXPECT_EQ(encode(WS_OP_TEXT, text("Hello"), RFC_MASK, 11).size(), 11u);
}

// ========== Decoding ==========

// RFC 6455 section 5.7: single-frame and fragmented unmasked text messages.
TEST(WsDecode, ReadsTheRfcHello) {
    WsDecoder decoder;
    EXPECT_EQ(feed(decoder, {0x81, 0x05, 0x48, 0x65, 0x6c, 0x6c, 0x6f}), WS_EVENT_TEXT);
    EXPECT_EQ(payloadOf(decoder), "Hello");
}

TEST(WsDecode, JoinsTheRfcFragmentsAroundAPing) {
    WsDecoder decoder;
    EXPECT_EQ(feed(decoder, {0x01, 0x03, 0x48, 0x65, 0x6c}), WS_EVENT_NONE);
    EXPECT_EQ(feed(decoder, Bytes{0x89, 0x05} + text("Hello")), WS_EVENT_PING);
    EXPECT_EQ(payloadOf(decoder), "Hello");
    EXPECT_EQ(feed(decoder, {0x80, 0x02, 0x6c, 0x6f}), WS_EVENT_TEXT);
    EXPECT_EQ(payloadOf(decoder), "Hello");
}

TEST(WsDecode, ReadsMessagesBackToBack) {
    WsDecoder decoder;
    EXPECT_EQ(feed(decoder, Bytes{0x81, 0x03} + text("one")), WS_EVENT_TEXT);
    EXPECT_EQ(payloadOf(decoder), "one");
    EXPECT_EQ(feed(decoder, {0x81, 0x00}), WS_EVENT_TEXT);
    EXPECT_EQ(payloadOf(decoder), "");
    EXPECT_EQ(feed(decoder, {0x8a, 0x00}), WS_EVENT_PONG);
    EXPECT_EQ(feed(decoder, Bytes{0x81, 0x03} + text("two")), WS_EVENT_TEXT);
    EXPECT_EQ(payloadOf(decoder), "two");
}

TEST(WsDecode, ReadsA16BitLengthUpToTheLimit) {
    WsDecoder decoder;
    EXPECT_EQ(feed(decoder, Bytes{0x81, 0x7e, 0x08, 0x00} + Bytes(WS_MAX_MESSAGE, 'x')), WS_EVENT_TEXT);
    EXPECT_EQ(payloadOf(decoder), std::string(WS_MAX_MESSAGE, 'x'));
}

TEST(WsDecode, ReadsTheServersCloseCode) {
    WsDecoder decoder;
    EXPECT_EQ(feed(decoder, Bytes{0x88, 0x05, 0x03, 0xe9} + text("bye")), WS_EVENT_CLOSE);
    EXPECT_EQ(decoder.closeCode(), 1001);
    decoder.reset();
    EXPECT_EQ(feed(decoder, {0x88, 0x00}), WS_EVENT_CLOSE);
    EXPECT_EQ(decoder.closeCode(), WS_CLOSE_NO_STATUS);
}

struct ViolationCase {
    const char* name;
    Bytes bytes;
    uint16_t code;
};

class WsViolation : public ::testing::TestWithParam<ViolationCase> {};

TEST_P(WsViolation, FailsTheConnection) {
    WsDecoder decoder;
    EXPECT_EQ(feed(decoder, GetParam().bytes), WS_EVENT_ERROR);
    EXPECT_EQ(decoder.closeCode(), GetParam().code);
    // Nothing after the violation is trusted.
    for (uint8_t byte : Bytes{0x81, 0x02, 'h', 'i'}) {
        EXPECT_EQ(decoder.push(byte), WS_EVENT_ERROR);
    }
}

INSTANTIATE_TEST_SUITE_P(
    Frames, WsViolation,
    ::testing::Values(
        ViolationCase{"ReservedBit", {0xc1}, 1002},
        ViolationCase{"ReservedDataOpcode", {0x83}, 1002},
        ViolationCase{"ReservedControlOpcode", {0x8b}, 1002},
        ViolationCase{"FragmentedPing", {0x09}, 1002},
        ViolationCase{"LongPing", {0x89, 0x7e}, 1002},
        ViolationCase{"MaskedServerFrame", {0x81, 0x85}, 1002},
        ViolationCase{"ContinuationWithoutAMessage", {0x80}, 1002},
        ViolationCase{"NewMessageInsideAnother", {0x01, 0x01, 'a', 0x81}, 1002},
        ViolationCase{"PaddedLength16", {0x81, 0x7e, 0x00, 0x7d}, 1002},
        ViolationCase{"PaddedLength64", {0x81, 0x7f, 0, 0, 0, 0, 0, 0, 0xff, 0xff}, 1002},
        ViolationCase{"NegativeLength64", {0x81, 0x7f, 0x80, 0, 0, 0, 0, 0, 0, 0}, 1002},
        ViolationCase{"TooBig16", {0x81, 0x7e, 0x08, 0x01}, 1009},
        ViolationCase{"TooBig64", {0x81, 0x7f, 0, 0, 0, 0, 0, 1, 0, 0}, 1009},
        ViolationCase{"HugeLength64", {0x81, 0x7f, 0x7f, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff, 0xff}, 1009},
        ViolationCase{"FragmentsTooBigTogether",
                      Bytes{0x01, 0x7e, 0x08, 0x00} + Bytes(WS_MAX_MESSAGE, 'x') + Bytes{0x80, 0x01}, 1009},
        ViolationCase{"Binary", {0x82}, 1003},
        ViolationCase{"InvalidUtf8", {0x81, 0x01, 0xff}, 1007},
        ViolationCase{"OneByteClose", {0x88, 0x01, 0x03}, 1002},
        ViolationCase{"ForbiddenCloseCode", {0x88, 0x02, 0x03, 0xed}, 1002},
        ViolationCase{"InvalidUtf8CloseReason", {0x88, 0x03, 0x03, 0xe8, 0xff}, 1007}),
    [](const ::testing::TestParamInfo<ViolationCase>& info) { return info.param.name; });

TEST(WsDecode, AcceptsACharacterSplitAcrossFragments) {
    WsDecoder decoder;
    EXPECT_EQ(feed(decoder, {0x01, 0x01, 0xc3}), WS_EVENT_NONE);
    EXPECT_EQ(feed(decoder, {0x80, 0x01, 0xbc}), WS_EVENT_TEXT);
    EXPECT_EQ(payloadOf(decoder), "\xc3\xbc");
}

TEST(WsDecode, ResetForgetsAPartialMessage) {
    WsDecoder decoder;
    feed(decoder, {0x01, 0x03, 'a', 'b'});
    decoder.reset();
    EXPECT_EQ(feed(decoder, Bytes{0x81, 0x02} + text("ok")), WS_EVENT_TEXT);
    EXPECT_EQ(payloadOf(decoder), "ok");
}

// ========== UTF-8 ==========

TEST(WsUtf8, AcceptsOnlyWellFormedText) {
    for (const char* good : {"", "abc", "N\xc3\xa9", "\xe2\x82\xac", "\xed\x9f\xbf", "\xf0\x9f\x8e\xb5",
                             "\xf4\x8f\xbf\xbf"}) {
        EXPECT_TRUE(wsIsUtf8(reinterpret_cast<const uint8_t*>(good), strlen(good))) << good;
    }
    // Stray continuation, truncated, overlong (2, 3 and 4 bytes), surrogate, beyond U+10FFFF.
    for (const char* bad : {"\x80", "\xc3", "\xc3z", "\xe2\x82", "\xc0\xaf", "\xe0\x80\xaf", "\xf0\x80\x80\xaf",
                            "\xed\xa0\x80", "\xf4\x90\x80\x80", "\xf8\x88\x80\x80\x80"}) {
        EXPECT_FALSE(wsIsUtf8(reinterpret_cast<const uint8_t*>(bad), strlen(bad)));
    }
}
