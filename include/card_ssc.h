#pragma once
#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

// Apple Super Serial Card Emulator (6551 ACIA)
// by Augusto Baffa dec 2026
//
// The serial line is a TCP socket: the card listens on a TCP port (default 1977)
// and the first client that connects (telnet, nc, putty in raw mode...) becomes
// the remote device.
//
// I/O map (n = slot):
//  DEVSEL $C0n1  DIP switch SW1 (read)
//         $C0n2  DIP switch SW2 (read)
//         $C0n8  ACIA data (R: receive / W: transmit)
//         $C0n9  ACIA status (R) / programmed reset (W)
//         $C0nA  ACIA command register
//         $C0nB  ACIA control register
//  IOSEL  $Cn00-$CnFF  firmware (ssc.rom offset $700)
//  IOSTB  $C800-$CFFF  firmware (ssc.rom offset $000-$7FF)

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <winsock2.h>
#include <ws2tcpip.h>
#ifdef _MSC_VER
#pragma comment(lib, "ws2_32.lib")
#endif
typedef SOCKET ssc_socket_t;
#define SSC_INVALID_SOCKET INVALID_SOCKET
#define ssc_closesocket closesocket
#else
#include <sys/types.h>
#include <sys/socket.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <arpa/inet.h>
#include <fcntl.h>
#include <unistd.h>
#include <errno.h>
typedef int ssc_socket_t;
#define SSC_INVALID_SOCKET (-1)
#define ssc_closesocket close
#endif

int ssc_slot = 2;
bool card_ssc = true;
int ssc_tcp_port = 1977;

class SuperSerialCard {

private:
	uint8_t rom[0x800];
	bool rom_loaded = false;

	// 6551 registers
	uint8_t command = 0;
	uint8_t control = 0;
	uint8_t status_reg = 0x10;   // TDRE
	uint8_t rx_data = 0;
	bool rx_full = false;
	bool irq = false;

	// receive queue
	uint8_t rxq[4096];
	int rxq_head = 0, rxq_tail = 0;

	ssc_socket_t listen_sock = SSC_INVALID_SOCKET;
	ssc_socket_t client_sock = SSC_INVALID_SOCKET;
	bool net_ok = false;
	int poll_div = 0;

	static void set_nonblocking(ssc_socket_t s) {
#ifdef _WIN32
		u_long mode = 1;
		ioctlsocket(s, FIONBIO, &mode);
#else
		int flags = fcntl(s, F_GETFL, 0);
		fcntl(s, F_SETFL, flags | O_NONBLOCK);
#endif
	}

	bool rxq_empty() { return rxq_head == rxq_tail; }
	bool rxq_full() { return ((rxq_tail + 1) % (int)sizeof(rxq)) == rxq_head; }

	void update_irq() {
		bool rx_irq = rx_full && !(command & 0x02);                 // receiver IRQ enabled when bit1 = 0
		bool tx_irq = ((command & 0x0C) == 0x04) && (status_reg & 0x10); // transmit IRQ when TC = 01
		bool dtr = (command & 0x01) != 0;
		irq = dtr && (rx_irq || tx_irq);
		if (irq) status_reg |= 0x80; else status_reg &= 0x7F;
	}

	void fill_rx() {
		if (!rx_full && !rxq_empty()) {
			rx_data = rxq[rxq_head];
			rxq_head = (rxq_head + 1) % (int)sizeof(rxq);
			rx_full = true;
			status_reg |= 0x08;
		}
	}

	void close_client() {
		if (client_sock != SSC_INVALID_SOCKET) {
			ssc_closesocket(client_sock);
			client_sock = SSC_INVALID_SOCKET;
			printf("SSC: client disconnected\n");
		}
	}

public:

	SuperSerialCard() {
		memset(rom, 0, sizeof(rom));
	}

	~SuperSerialCard() {
		close_client();
		if (listen_sock != SSC_INVALID_SOCKET) ssc_closesocket(listen_sock);
	}

	int init(const char *rom_filename, int tcp_port) {
		printf("Loading rom: %s\n", rom_filename);
		FILE *f = fopen(rom_filename, "rb");
		if (!f) {
			fprintf(stderr, "SSC: can't find '%s' (Super Serial Card firmware 341-0065, 2KB). PR#%d/IN#%d won't work.\n", rom_filename, ssc_slot, ssc_slot);
		}
		else {
			rom_loaded = fread(rom, 1, sizeof(rom), f) == sizeof(rom);
			fclose(f);
		}

		if (tcp_port <= 0) return 0;

#ifdef _WIN32
		WSADATA wsa;
		if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) return -1;
#endif
		listen_sock = socket(AF_INET, SOCK_STREAM, 0);
		if (listen_sock == SSC_INVALID_SOCKET) return -1;
		int yes = 1;
		setsockopt(listen_sock, SOL_SOCKET, SO_REUSEADDR, (const char *)&yes, sizeof(yes));
		struct sockaddr_in sa;
		memset(&sa, 0, sizeof(sa));
		sa.sin_family = AF_INET;
		sa.sin_addr.s_addr = htonl(INADDR_ANY);
		sa.sin_port = htons((unsigned short)tcp_port);
		if (bind(listen_sock, (struct sockaddr *)&sa, sizeof(sa)) != 0 || listen(listen_sock, 1) != 0) {
			fprintf(stderr, "SSC: can't listen on TCP port %d\n", tcp_port);
			ssc_closesocket(listen_sock);
			listen_sock = SSC_INVALID_SOCKET;
			return -1;
		}
		set_nonblocking(listen_sock);
		net_ok = true;
		printf("SSC slot %d: serial port on TCP port %d\n", ssc_slot, tcp_port);
		return 0;
	}

	void reset() {
		// hardware reset: control = 0, command = 0 (SY6551 datasheet)
		command = 0;
		control = 0;
		status_reg = 0x10;
		rx_full = false;
		irq = false;
	}

	bool irq_pending() { return irq; }

	bool connected() { return client_sock != SSC_INVALID_SOCKET; }

	// called periodically by the main loop
	void poll() {
		if (!net_ok) return;

		if (client_sock == SSC_INVALID_SOCKET) {
			struct sockaddr_in ca;
#ifdef _WIN32
			int len = sizeof(ca);
#else
			socklen_t len = sizeof(ca);
#endif
			ssc_socket_t s = accept(listen_sock, (struct sockaddr *)&ca, &len);
			if (s != SSC_INVALID_SOCKET) {
				set_nonblocking(s);
				int yes = 1;
				setsockopt(s, IPPROTO_TCP, TCP_NODELAY, (const char *)&yes, sizeof(yes));
				client_sock = s;
				printf("SSC: client connected\n");
			}
		}

		if (client_sock != SSC_INVALID_SOCKET) {
			uint8_t buf[256];
			while (!rxq_full()) {
				int room = (int)sizeof(buf);
				int n = recv(client_sock, (char *)buf, room, 0);
				if (n > 0) {
					for (int i = 0; i < n && !rxq_full(); i++) {
						rxq[rxq_tail] = buf[i];
						rxq_tail = (rxq_tail + 1) % (int)sizeof(rxq);
					}
				}
				else if (n == 0) {
					close_client();
					break;
				}
				else {
#ifdef _WIN32
					if (WSAGetLastError() != WSAEWOULDBLOCK) close_client();
#else
					if (errno != EAGAIN && errno != EWOULDBLOCK) close_client();
#endif
					break;
				}
			}
		}
		fill_rx();
		update_irq();
	}

	// inject bytes as if they came from the serial line (used by tests)
	void receive(const char *s) {
		while (*s && !rxq_full()) {
			rxq[rxq_tail] = (uint8_t)*s++;
			rxq_tail = (rxq_tail + 1) % (int)sizeof(rxq);
		}
		fill_rx();
		update_irq();
	}

	void transmit(uint8_t v) {
		if (client_sock != SSC_INVALID_SOCKET) {
			char c = (char)v;
			if (send(client_sock, &c, 1, 0) < 0) {
#ifdef _WIN32
				if (WSAGetLastError() != WSAEWOULDBLOCK) close_client();
#else
				if (errno != EAGAIN && errno != EWOULDBLOCK) close_client();
#endif
			}
		}
		if (echo_stdout) {
			fputc(v & 0x7F, stdout);
			fflush(stdout);
		}
	}

	bool echo_stdout = false;

	// IOSEL ($Cn00-$CnFF)
	uint8_t getRomIoSel(uint16_t addr) {
		return rom[0x700 | (addr & 0xFF)];
	}

	// IOSTB ($C800-$CFFF)
	uint8_t getSLOTC8XX(uint16_t addr) {
		return rom[addr & 0x7FF];
	}

	// DEVSEL ($C0n0-$C0nF)
	uint8_t read(uint16_t addr) {
		switch (addr & 0x0F) {
		case 0x1: // SW1: baud 9600 (0xE), firmware mode CIC (0)
			return 0xE0;
		case 0x2: // SW2: 1 stop bit, 8 data bits, no parity, no auto LF; bit0 = CTS (active low, always ready)
			return 0x02;
		case 0x8: {
			uint8_t v = rx_data;
			rx_full = false;
			status_reg &= ~0x08;
			fill_rx();
			update_irq();
			return v;
		}
		case 0x9: {
			// status: bit6 DSR (0 = ready), bit5 DCD (0 = carrier)
			// DSR/DCD are always active, so the firmware doesn't hang when nobody is
			// connected to the TCP port (the output is just discarded)
			uint8_t st = status_reg & 0x9F;
			st |= 0x10; // transmitter always empty
			// reading the status clears the IRQ
			uint8_t r = st;
			status_reg &= 0x7F;
			irq = false;
			return r;
		}
		case 0xA:
			return command;
		case 0xB:
			return control;
		}
		return 0x00;
	}

	void write(uint16_t addr, uint8_t val) {
		switch (addr & 0x0F) {
		case 0x8:
			transmit(val);
			status_reg |= 0x10;
			update_irq();
			break;
		case 0x9: // programmed reset
			command &= 0xE0;
			status_reg &= ~0x04;
			update_irq();
			break;
		case 0xA:
			command = val;
			update_irq();
			break;
		case 0xB:
			control = val;
			break;
		}
	}
};
