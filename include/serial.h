// Copied from the Baffa 2+ emulator (https://github.com/abaffa/baffa-2_emulator), GPL v2.
// Used here by the Super Serial Card (slot 2): the SSC 6551 talks to this modem.
// serial.h - Byte-stream endpoint attached to a Z180 ASCI channel.
// ASCI0 (PORT_A) -> host ANSI terminal (stdin/stdout)
// ASCI1 (PORT_B) -> ESP modem emulation (Hayes AT over TCP) or a real ESP32 on a host tty
#pragma once
#include <cstdint>

class ISerialEndpoint {
public:
    virtual ~ISerialEndpoint() = default;
    // Called by the board when the Z180 transmits a byte (TDR -> wire).
    virtual void txFromCpu(uint8_t b) = 0;
    // Polled by the ASCI when RDR is empty. Return true and fill b if a byte is waiting.
    virtual bool rxToCpu(uint8_t& b) = 0;
    // Periodic housekeeping (sockets, timers, stdin polling). nowMs = host monotonic ms.
    virtual void poll(uint64_t nowMs) { (void)nowMs; }
    // Modem-control lines as seen by the Z180 (active low on the real pins).
    virtual bool dcd() const { return true; }   // carrier present
    virtual bool cts() const { return true; }   // clear to send
};

class NullSerial : public ISerialEndpoint {
public:
    void txFromCpu(uint8_t) override {}
    bool rxToCpu(uint8_t&) override { return false; }
};
