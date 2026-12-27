#include <gtest/gtest.h>
#include <deque>
#include <string>
#include <vector>
// After the standard headers: the shim defines min and max as macros.
#include <Arduino.h>
#include <Client.h>
#include "test_helpers.h"
#include "ws_client.h"

namespace {

const unsigned long RESPONSE_TIMEOUT = 3000;
const unsigned long IDLE_TIMEOUT = 45000;

/** A network connection the test plays the server's side of. */
class FakeSocket : public Client {
public:
    std::string host;
    uint16_t port = 0;
    int connects = 0;
    bool refuse = false;
    bool up = false;
    std::deque<uint8_t> inbound;
    std::string written;
    /** Bytes accepted by each successive write; unlimited once it is empty. */
    std::deque<size_t> writeLimits;
    std::vector<size_t> writeSizes;

    void serve(const std::string& bytes) { inbound.insert(inbound.end(), bytes.begin(), bytes.end()); }

    int connect(IPAddress, uint16_t) override { return 0; }
    int connect(const char* h, uint16_t p) override {
        connects++;
        host = h;
        port = p;
        up = !refuse;
        return up ? 1 : 0;
    }
    size_t write(uint8_t b) override { return write(&b, 1); }
    size_t write(const uint8_t* buf, size_t size) override {
        writeSizes.push_back(size);
        size_t accepted = size;
        if (!writeLimits.empty()) {
            if (writeLimits.front() < accepted) {
                accepted = writeLimits.front();
            }
            writeLimits.pop_front();
        }
        written.append(reinterpret_cast<const char*>(buf), accepted);
        return accepted;
    }
    int available() override { return static_cast<int>(inbound.size()); }
    int read() override {
        if (inbound.empty()) {
            return -1;
        }
        int b = inbound.front();
        inbound.pop_front();
        return b;
    }
    int read(uint8_t* buf, size_t size) override {
        size_t n = 0;
        while (n < size && !inbound.empty()) {
            buf[n++] = static_cast<uint8_t>(read());
        }
        return n > 0 ? static_cast<int>(n) : -1;  // what the Giga's client returns when empty
    }
    int peek() override { return inbound.empty() ? -1 : inbound.front(); }
    void flush() override {}
    void stop() override {
        up = false;
        inbound.clear();
    }
    uint8_t connected() override { return up || !inbound.empty(); }
    operator bool() override { return up; }
};

bool randomWorks;
uint8_t randomNext;

bool testRandom(uint8_t* out, size_t length) {
    for (size_t i = 0; i < length; i++) {
        out[i] = randomNext++;
    }
    return randomWorks;
}

struct Frame {
    int opcode;
    std::string mask;
    std::string payload;
};

class WsClientTest : public ::testing::Test {
protected:
    FakeSocket socket;
    WsClient client{socket, testRandom, RESPONSE_TIMEOUT, IDLE_TIMEOUT};
    std::vector<std::string> messages;
    WsRequest request = {"orchestrator.example", 8090, "/ws", "X-Auto-DJ-Key", "test-key"};

    void SetUp() override {
        setMillis(1000);
        randomWorks = true;
        randomNext = 0;
        client.onText(
            [](void* context, const char* text, size_t length) {
                static_cast<WsClientTest*>(context)->messages.push_back(std::string(text, length));
            },
            this);
    }

    std::string acceptance() {
        const std::string name = "Sec-WebSocket-Key: ";
        size_t start = socket.written.rfind(name) + name.size();
        std::string key = socket.written.substr(start, WS_KEY_SIZE - 1);
        char accept[WS_ACCEPT_SIZE];
        wsComputeAccept(key.c_str(), accept);
        return std::string("HTTP/1.1 101 Switching Protocols\r\nUpgrade: websocket\r\n"
                           "Connection: Upgrade\r\nSec-WebSocket-Accept: ") +
               accept + "\r\n\r\n";
    }

    void open() {
        ASSERT_TRUE(client.begin(request));
        socket.serve(acceptance());
        client.poll();
        ASSERT_TRUE(client.isOpen()) << client.reason();
        socket.written.clear();
        socket.writeSizes.clear();
    }

    /** Parse and unmask the client frames written since open(). */
    std::vector<Frame> sent() {
        std::vector<Frame> frames;
        const std::string& w = socket.written;
        size_t at = 0;
        while (at < w.size()) {
            Frame frame;
            EXPECT_EQ(w[at] & 0xf0, 0x80);
            frame.opcode = w[at] & 0x0f;
            EXPECT_TRUE(w[at + 1] & 0x80) << "client frames must be masked";
            size_t length = w[at + 1] & 0x7f;
            at += 2;
            if (length == 126) {
                length = (static_cast<uint8_t>(w[at]) << 8) | static_cast<uint8_t>(w[at + 1]);
                at += 2;
            }
            frame.mask = w.substr(at, 4);
            at += 4;
            for (size_t i = 0; i < length; i++) {
                frame.payload += static_cast<char>(w[at + i] ^ frame.mask[i % 4]);
            }
            at += length;
            frames.push_back(frame);
        }
        return frames;
    }

    bool send(const std::string& s) { return client.sendText(s.data(), s.size()); }
};

std::string serverText(const std::string& s) {
    return std::string("\x81") + static_cast<char>(s.size()) + s;
}

const std::string PING("\x89\x02hi", 4);

}  // namespace

// ========== Handshake ==========

TEST_F(WsClientTest, ConnectsByHostnameAndSendsTheKey) {
    ASSERT_TRUE(client.begin(request));
    EXPECT_EQ(socket.host, "orchestrator.example");
    EXPECT_EQ(socket.port, 8090);
    EXPECT_NE(socket.written.find("X-Auto-DJ-Key: test-key\r\n"), std::string::npos);
    EXPECT_EQ(client.state(), WS_HANDSHAKE);
    EXPECT_FALSE(send("too early"));
    socket.serve(acceptance());
    client.poll();
    EXPECT_TRUE(client.isOpen());
    EXPECT_EQ(client.httpStatus(), 101);
}

TEST_F(WsClientTest, UsesANewHandshakeKeyEachTime) {
    client.begin(request);
    std::string first = socket.written;
    socket.written.clear();
    client.begin(request);
    EXPECT_NE(first, socket.written);
}

TEST_F(WsClientTest, HandlesAResponseArrivingOneByteAtATime) {
    client.begin(request);
    for (char c : acceptance() + serverText("first")) {
        EXPECT_TRUE(messages.empty());
        socket.serve(std::string(1, c));
        client.poll();
    }
    EXPECT_EQ(messages, std::vector<std::string>{"first"});
}

TEST_F(WsClientTest, KeepsFramesThatArriveWithTheResponse) {
    client.begin(request);
    socket.serve(acceptance() + serverText("one") + serverText("two"));
    client.poll();
    EXPECT_EQ(messages, (std::vector<std::string>{"one", "two"}));
}

TEST_F(WsClientTest, FailsWhenTheTransportCannotConnect) {
    socket.refuse = true;
    EXPECT_FALSE(client.begin(request));
    EXPECT_EQ(client.state(), WS_CLOSED);
}

TEST_F(WsClientTest, FailsWithoutRandomness) {
    randomWorks = false;
    EXPECT_FALSE(client.begin(request));
    EXPECT_EQ(socket.connects, 0);
}

TEST_F(WsClientTest, ReportsARejectedKey) {
    client.begin(request);
    socket.serve("HTTP/1.1 401 Unauthorized\r\n\r\n");
    client.poll();
    EXPECT_EQ(client.state(), WS_CLOSED);
    EXPECT_EQ(client.httpStatus(), 401);
    EXPECT_FALSE(socket.up);
}

TEST_F(WsClientTest, RejectsAWrongAcceptValue) {
    client.begin(request);
    std::string response = acceptance();
    response[response.find("Accept: ") + 8] ^= 1;
    socket.serve(response);
    client.poll();
    EXPECT_EQ(client.state(), WS_CLOSED);
    EXPECT_FALSE(socket.up);
}

TEST_F(WsClientTest, RejectsAnEndlessResponse) {
    client.begin(request);
    for (int i = 0; i < 4 && client.state() != WS_CLOSED; i++) {
        socket.serve(std::string(1024, 'x'));
        client.poll();
    }
    EXPECT_EQ(client.state(), WS_CLOSED);
}

TEST_F(WsClientTest, GivesUpOnASlowHandshake) {
    client.begin(request);
    advanceMillis(RESPONSE_TIMEOUT - 1);
    socket.serve("HTTP/1.1 ");  // trickling bytes does not extend the limit
    client.poll();
    EXPECT_EQ(client.state(), WS_HANDSHAKE);
    advanceMillis(1);
    client.poll();
    EXPECT_EQ(client.state(), WS_CLOSED);
    EXPECT_FALSE(socket.up);
}

// ========== Messages ==========

TEST_F(WsClientTest, MasksEveryFrameWithAFreshMask) {
    open();
    EXPECT_TRUE(send("same"));
    EXPECT_TRUE(send("same"));
    std::vector<Frame> frames = sent();
    ASSERT_EQ(frames.size(), 2u);
    EXPECT_EQ(frames[0].payload, "same");
    EXPECT_EQ(frames[1].payload, "same");
    EXPECT_NE(frames[0].mask, frames[1].mask);
}

TEST_F(WsClientTest, SendsAMessageLongerThanAHeartbeat) {
    open();
    std::string heartbeat(400, 'h');
    EXPECT_TRUE(send(heartbeat));
    ASSERT_EQ(sent().size(), 1u);
    EXPECT_EQ(sent()[0].payload, heartbeat);
}

TEST_F(WsClientTest, RefusesAnOversizedMessageAndStaysOpen) {
    open();
    EXPECT_FALSE(send(std::string(WS_MAX_MESSAGE + 100, 'x')));
    EXPECT_TRUE(send("ok"));
    ASSERT_EQ(sent().size(), 1u);
    EXPECT_TRUE(client.isOpen());
}

TEST_F(WsClientTest, NeverSendsAnUnmaskedFrame) {
    open();
    randomWorks = false;
    EXPECT_FALSE(send("secret"));
    EXPECT_TRUE(socket.written.empty());
}

TEST_F(WsClientTest, AnswersAPingWithItsPayload) {
    open();
    socket.serve(PING);
    client.poll();
    ASSERT_EQ(sent().size(), 1u);
    EXPECT_EQ(sent()[0].opcode, WS_OP_PONG);
    EXPECT_EQ(sent()[0].payload, "hi");
}

TEST_F(WsClientTest, ReadsABoundedAmountPerPoll) {
    open();
    for (int i = 0; i < 100; i++) {
        socket.serve(serverText(std::string(100, 'x')));
    }
    client.poll();
    EXPECT_GT(messages.size(), 0u);
    EXPECT_LT(messages.size(), 100u);
    for (int i = 0; i < 20; i++) {
        client.poll();
    }
    EXPECT_EQ(messages.size(), 100u);
}

// ========== Partial writes ==========

TEST_F(WsClientTest, FinishesAPartialWriteLater) {
    open();
    socket.writeLimits = {3, 4};
    EXPECT_TRUE(send("one"));
    EXPECT_TRUE(send("two"));
    client.poll();
    std::vector<Frame> frames = sent();
    ASSERT_EQ(frames.size(), 2u);
    EXPECT_EQ(frames[0].payload, "one");
    EXPECT_EQ(frames[1].payload, "two");
}

// A TLS write that could not proceed must be repeated with the same length, or
// Mbed TLS reports bytes as sent that never were.
TEST_F(WsClientTest, RepeatsABlockedWriteWithTheSameLength) {
    open();
    socket.writeLimits = {0, 0};
    EXPECT_TRUE(send("one"));
    size_t blocked = socket.writeSizes.back();
    EXPECT_TRUE(send("second"));
    client.poll();
    ASSERT_GE(socket.writeSizes.size(), 3u);
    EXPECT_EQ(socket.writeSizes[1], blocked);
    EXPECT_EQ(socket.writeSizes[2], blocked);
    std::vector<Frame> frames = sent();
    ASSERT_EQ(frames.size(), 2u);
    EXPECT_EQ(frames[1].payload, "second");
}

TEST_F(WsClientTest, DropsAConnectionThatStopsAcceptingData) {
    open();
    socket.writeLimits = {0, 2, 0, 0, 0};
    EXPECT_TRUE(send("one"));
    advanceMillis(RESPONSE_TIMEOUT - 1);
    client.poll();  // two bytes go out, so the limit starts again
    advanceMillis(RESPONSE_TIMEOUT - 1);
    client.poll();
    EXPECT_TRUE(client.isOpen());
    advanceMillis(1);
    client.poll();
    EXPECT_EQ(client.state(), WS_CLOSED);
    EXPECT_FALSE(socket.up);
}

TEST_F(WsClientTest, NeverRepeatsAMessageAfterReconnecting) {
    open();
    socket.writeLimits = {0};
    EXPECT_TRUE(send("toggle"));
    socket.stop();
    client.poll();
    EXPECT_EQ(client.state(), WS_CLOSED);
    socket.written.clear();
    open();
    client.poll();
    EXPECT_TRUE(socket.written.empty());
}

// ========== Closing ==========

TEST_F(WsClientTest, AnswersTheServersClose) {
    open();
    socket.serve(std::string("\x88\x02\x03\xe9", 4));
    client.poll();
    EXPECT_EQ(client.state(), WS_CLOSED);
    ASSERT_EQ(sent().size(), 1u);
    EXPECT_EQ(sent()[0].opcode, WS_OP_CLOSE);
    EXPECT_EQ(sent()[0].payload, "\x03\xe9");
    EXPECT_FALSE(socket.up);
}

TEST_F(WsClientTest, WaitsForTheServersHalfOfAClose) {
    open();
    client.close();
    EXPECT_EQ(client.state(), WS_CLOSING);
    EXPECT_FALSE(send("late"));
    socket.serve(serverText("ignored") + std::string("\x88\x02\x03\xe8", 4));
    client.poll();
    EXPECT_EQ(client.state(), WS_CLOSED);
    EXPECT_TRUE(messages.empty());
    ASSERT_EQ(sent().size(), 1u);  // the close is not answered with a second one
    EXPECT_EQ(sent()[0].payload, "\x03\xe8");
}

TEST_F(WsClientTest, StopsWaitingForACloseThatNeverComes) {
    open();
    client.close();
    advanceMillis(RESPONSE_TIMEOUT);
    client.poll();
    EXPECT_EQ(client.state(), WS_CLOSED);
    EXPECT_FALSE(socket.up);
}

TEST_F(WsClientTest, ClosesOnAProtocolViolation) {
    open();
    socket.serve(std::string("\x81\x85", 2) + serverText("after"));
    client.poll();
    EXPECT_EQ(client.state(), WS_CLOSED);
    ASSERT_EQ(sent().size(), 1u);
    EXPECT_EQ(sent()[0].opcode, WS_OP_CLOSE);
    EXPECT_EQ(sent()[0].payload, "\x03\xea");
    EXPECT_TRUE(messages.empty());
    EXPECT_FALSE(socket.up);
}

TEST_F(WsClientTest, NoticesADroppedConnectionAfterReadingTheRest) {
    open();
    socket.serve(serverText("last"));
    socket.up = false;
    client.poll();
    EXPECT_EQ(messages, std::vector<std::string>{"last"});
    EXPECT_EQ(client.state(), WS_CLOSED);
}

// ========== Dead connections ==========

TEST_F(WsClientTest, DropsASilentConnection) {
    open();
    advanceMillis(IDLE_TIMEOUT - 1);
    client.poll();
    EXPECT_TRUE(client.isOpen());
    advanceMillis(1);
    client.poll();
    EXPECT_EQ(client.state(), WS_CLOSED);
    EXPECT_FALSE(socket.up);
}

TEST_F(WsClientTest, SendingDoesNotHideASilentServer) {
    open();
    advanceMillis(IDLE_TIMEOUT);
    EXPECT_TRUE(send("heartbeat"));
    client.poll();
    EXPECT_EQ(client.state(), WS_CLOSED);
}

TEST_F(WsClientTest, StaysOpenWhileTheServerPings) {
    open();
    for (int i = 0; i < 20; i++) {
        advanceMillis(15000);
        socket.serve(PING);
        client.poll();
    }
    EXPECT_TRUE(client.isOpen());
    EXPECT_EQ(sent().size(), 20u);
}

// loop() can stall for longer than the timeout while WiFi reconnects.
TEST_F(WsClientTest, ReadsWaitingDataBeforeJudgingSilence) {
    open();
    advanceMillis(IDLE_TIMEOUT * 2);
    socket.serve(PING);
    client.poll();
    EXPECT_TRUE(client.isOpen());
}

TEST_F(WsClientTest, SurvivesTheClockWrapping) {
    setMillis(~0UL - 10);
    open();
    advanceMillis(20);
    client.poll();
    EXPECT_TRUE(client.isOpen());
}
