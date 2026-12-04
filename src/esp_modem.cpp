// Copied from the Baffa 2+ emulator (https://github.com/abaffa/baffa-2_emulator), GPL v2.
// Used here by the Super Serial Card (slot 2): the SSC 6551 talks to this modem.
// esp_modem.cpp - Hayes AT modem over TCP (Winsock / POSIX via host/net.h)
#include "esp_modem.h"
#include <algorithm>
#include <cctype>
#include "net.h"

EspModem::EspModem(int listenPort) {
    net::init();
    if (listenPort > 0) listen_ = net::listenOn(listenPort);
}

EspModem::~EspModem() { hangup(); net::close(listen_); net::close(pending_); }

void EspModem::say(const std::string& s) { for (char c : s) toCpu_.push_back(uint8_t(c)); }

void EspModem::result(const char* verbose, int numeric) {
    if (quiet_) return;
    if (verbose_) say(std::string("\r\n") + verbose + "\r\n");
    else say(std::to_string(numeric) + "\r");
}

// ---------------------------------------------------------------- CPU -> modem
void EspModem::txFromCpu(uint8_t b) {
    if (online_) {
        // "+++" escape: 1 s silence, three '+', 1 s silence (checked in poll)
        if (b == '+' && (plusCount_ > 0 || now_ - lastTx_ >= 1000)) {
            ++plusCount_; plusTime_ = now_; lastTx_ = now_;
            if (plusCount_ <= 3) return;            // hold back until we know
        }
        if (plusCount_ > 0) {                       // false alarm: flush held '+'
            const uint8_t p = '+';
            for (int i = 0; i < (std::min)(plusCount_, 3); ++i) sendNet(&p, 1);
            plusCount_ = 0;
        }
        sendNet(&b, 1); lastTx_ = now_;
        return;
    }
    // command mode
    if (echo_) toCpu_.push_back(b);
    if (b == '\r') {
        std::string line = cmd_; cmd_.clear();
        if (line.size() >= 2) handleCommand(line);
    } else if (b == 8 || b == 127) {
        if (!cmd_.empty()) cmd_.pop_back();
    } else if (b >= 32 && cmd_.size() < 120) {
        cmd_ += char(b);
    }
}

bool EspModem::rxToCpu(uint8_t& b) {
    if (toCpu_.empty()) return false;
    b = toCpu_.front(); toCpu_.pop_front(); return true;
}

// ---------------------------------------------------------------- AT parser
void EspModem::handleCommand(const std::string& raw) {
    std::string up = raw; for (auto& c : up) c = char(std::toupper(uint8_t(c)));
    if (up.rfind("AT", 0) != 0) return;
    std::string s = up.substr(2), orig = raw.substr(2);
    size_t i = 0;
    auto num = [&](int def) { int v = 0; bool any = false;
        while (i < s.size() && std::isdigit(uint8_t(s[i]))) { v = v * 10 + (s[i++] - '0'); any = true; }
        return any ? v : def; };

    while (i < s.size()) {
        const char c = s[i++];
        switch (c) {
        case ' ': break;
        case 'E': echo_ = num(0) != 0; break;
        case 'V': verbose_ = num(0) != 0; break;
        case 'Q': quiet_ = num(0) != 0; break;
        case 'Z': echo_ = verbose_ = telnet_ = true; quiet_ = false; autoAnswer_ = 0; num(0); break;
        case 'I': num(0); say("\r\nBaffa 2+ ESP modem emulator (Hayes AT / TCP)\r\n"); break;
        case 'H': num(0); hangup(); break;
        case '&': if (i < s.size()) { ++i; num(0); } break;            // &F, &W ... accepted
        case 'S': { int r = num(0);
                    if (i < s.size() && s[i] == '=') { ++i; int v = num(0); if (r == 0) autoAnswer_ = v; }
                    else if (i < s.size() && s[i] == '?') { ++i; if (r == 0) say("\r\n" + std::to_string(autoAnswer_) + "\r\n"); }
                    break; }
        case 'N': if (s.compare(i, 2, "ET") == 0) { i += 2; telnet_ = num(1) != 0; } break;
        case 'O': num(0); if (sock_ != net::NONE) { online_ = true; result("CONNECT", 1); } else result("NO CARRIER", 3); return;
        case 'A':                                                       // answer
            if (pending_ != net::NONE) { sock_ = pending_; pending_ = net::NONE; online_ = true; rings_ = 0; result("CONNECT", 1); }
            else result("ERROR", 4);
            return;
        case 'D': {                                                     // ATD[T|P]host[:port]
            if (i < s.size() && (s[i] == 'T' || s[i] == 'P')) ++i;
            std::string target = orig.substr(i);
            target.erase(std::remove(target.begin(), target.end(), ' '), target.end());
            if (dial(target)) result("CONNECT", 1); else result("NO CARRIER", 3);
            return;
        }
        default: result("ERROR", 4); return;
        }
    }
    result("OK", 0);
}

bool EspModem::dial(const std::string& target) {
    if (target.empty()) return false;
    std::string host = target, port = "23";
    const size_t p = target.rfind(':');                   // (C++11: no if-initializer)
    if (p != std::string::npos) { host = target.substr(0, p); port = target.substr(p + 1); }
    const intptr_t fd = net::connectTo(host, port, 10);    // blocks the emulation up to 10 s
    if (fd == net::NONE) return false;
    net::setInt(fd, IPPROTO_TCP, TCP_NODELAY, 1);
    hangup();
    sock_ = fd; online_ = true; iacState_ = 0;
    return true;
}

void EspModem::hangup() {
    net::close(sock_); sock_ = net::NONE;
    online_ = false; plusCount_ = 0;
}

void EspModem::sendNet(const uint8_t* p, size_t n) {
    if (sock_ == net::NONE) return;
    for (size_t k = 0; k < n; ++k) {
        const uint8_t buf[2] = {p[k], 0xFF};
        const int len = (telnet_ && p[k] == 0xFF) ? 2 : 1;      // escape IAC
        if (!net::sendAll(sock_, buf, len)) { hangup(); result("NO CARRIER", 3); return; }
    }
}

// ---------------------------------------------------------------- network -> CPU
void EspModem::netReceive() {
    uint8_t buf[512];
    if (toCpu_.size() > 4096) return;                     // back-pressure
    const int n = net::recvSome(sock_, buf, int(sizeof buf));
    if (n < 0) { hangup(); result("NO CARRIER", 3); return; }
    for (int k = 0; k < n; ++k) {
        const uint8_t c = buf[k];
        if (!telnet_) { if (online_) toCpu_.push_back(c); continue; }
        switch (iacState_) {
        case 0: if (c == 0xFF) iacState_ = 1; else if (online_) toCpu_.push_back(c); break;
        case 1:
            if (c == 0xFF) { if (online_) toCpu_.push_back(0xFF); iacState_ = 0; }
            else if (c >= 0xFB && c <= 0xFE) { iacCmd_ = c; iacState_ = 2; }
            else if (c == 0xFA) iacState_ = 3;           // subnegotiation
            else iacState_ = 0;
            break;
        case 2: {                                         // option negotiation: accept ECHO(1)/SGA(3)
            const bool ok = (c == 1 || c == 3);
            uint8_t reply[3] = {0xFF, 0, c};
            if (iacCmd_ == 0xFD) reply[1] = ok ? 0xFB : 0xFC;      // DO   -> WILL/WONT
            else if (iacCmd_ == 0xFB) reply[1] = ok ? 0xFD : 0xFE; // WILL -> DO/DONT
            if (reply[1]) net::sendAll(sock_, reply, 3);
            iacState_ = 0; break;
        }
        case 3: if (c == 0xFF) iacState_ = 4; break;
        case 4: iacState_ = (c == 0xF0) ? 0 : 3; break;
        }
    }
}

void EspModem::poll(uint64_t nowMs) {
    now_ = nowMs;
    // +++ guard time elapsed -> command mode
    if (online_ && plusCount_ == 3 && now_ - plusTime_ >= 1000) {
        plusCount_ = 0; online_ = false; result("OK", 0);
    }
    if (sock_ != net::NONE) netReceive();

    // incoming calls
    if (listen_ != net::NONE && sock_ == net::NONE && pending_ == net::NONE) {
        const intptr_t fd = net::acceptOne(listen_);
        if (fd != net::NONE) { pending_ = fd; rings_ = 0; lastRing_ = 0; }
    }
    if (pending_ != net::NONE && now_ - lastRing_ >= 3000) {
        lastRing_ = now_; ++rings_;
        result("RING", 2);
        if (autoAnswer_ > 0 && rings_ >= autoAnswer_) {
            sock_ = pending_; pending_ = net::NONE; online_ = true; rings_ = 0; result("CONNECT", 1);
        }
    }
}
