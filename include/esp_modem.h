// Copied from the Baffa 2+ emulator (https://github.com/abaffa/baffa-2_emulator), GPL v2.
// Used here by the Super Serial Card (slot 2): the SSC 6551 talks to this modem.
// esp_modem.h - Emulates the ESP-01/ESP32 "WiFi Hayes modem" firmware on PORT_B (ASCI1).
// Command mode: AT, ATZ, AT&F, ATI, ATE0/1, ATV0/1, ATQ0/1, ATH, ATO, ATA,
//               ATDT host[:port] (default 23), ATNET0/1 (telnet IAC handling), ATS0=n.
// Online mode: transparent TCP; "+++" with 1 s guard time returns to command mode.
// Optional listen port: incoming connection produces RING (auto-answer with ATS0>0).
#pragma once
#include <string>
#include <deque>
#include <cstdint>
#include "serial.h"

class EspModem : public ISerialEndpoint {
public:
    explicit EspModem(int listenPort = 0);
    ~EspModem() override;

    void txFromCpu(uint8_t b) override;
    bool rxToCpu(uint8_t& b) override;
    void poll(uint64_t nowMs) override;
    bool dcd() const override { return sock_ != -1 && online_; }

private:
    void handleCommand(const std::string& line);
    void result(const char* verbose, int numeric);
    void say(const std::string& s);
    bool dial(const std::string& target);
    void hangup();
    void sendNet(const uint8_t* p, size_t n);
    void netReceive();

    intptr_t sock_ = -1, listen_ = -1, pending_ = -1;   // sockets (see host/net.h)
    bool online_ = false, echo_ = true, verbose_ = true, quiet_ = false, telnet_ = true;
    int autoAnswer_ = 0, rings_ = 0;
    std::string cmd_;
    std::deque<uint8_t> toCpu_;
    // +++ escape detection
    uint64_t now_ = 0, lastTx_ = 0, plusTime_ = 0; int plusCount_ = 0;
    uint64_t lastRing_ = 0;
    // telnet IAC parser
    int iacState_ = 0; uint8_t iacCmd_ = 0;
};
