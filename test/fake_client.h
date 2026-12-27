/**
 * FakeClient: a test double for Arduino's Client class. The test plays the
 * server: it queues bytes to be read and inspects the bytes written.
 */
#ifndef FAKE_CLIENT_H
#define FAKE_CLIENT_H

#include <deque>
#include <string>
#include <vector>
// After the standard headers: the shim defines min and max as macros.
#include <Arduino.h>
#include <Client.h>

class FakeClient : public Client {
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

#endif // FAKE_CLIENT_H
