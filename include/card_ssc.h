#pragma once
#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include "serial.h"

// Apple Super Serial Card Emulator (6551 ACIA)
// by Augusto Baffa dec 2026
//
// The serial line is connected to the same ESP "WiFi Hayes modem" emulation
// used by the Baffa 2+ emulator (esp_modem.h / esp_modem.cpp):
//   AT, ATZ, ATI, ATE0/1, ATV0/1, ATQ0/1, ATH, ATO, ATA, ATS0=n, ATNET0/1
//   ATDT host[:port]  (default port 23) -> CONNECT, transparent TCP
//   "+++" with 1 s guard time returns to command mode
//   -modem-listen <port>: incoming TCP calls produce RING (ATA or ATS0=1 to answer)
//
// Example (Applesoft):  PR#2  then  PRINT "ATDT bbs.example.com:23"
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

int ssc_slot = 2;
bool card_ssc = true;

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

	ISerialEndpoint *line = NULL;   // the modem (or anything else on the RS-232 port)

	// word length from the control register (bits 6-5: 00 = 8, 01 = 7, 10 = 6, 11 = 5 bits)
	uint8_t word_mask() {
		int bits = 8 - ((control >> 5) & 3);
		return (uint8_t)((1 << bits) - 1);
	}

	void update_irq() {
		bool rx_irq = rx_full && !(command & 0x02);                      // receiver IRQ enabled when bit1 = 0
		bool tx_irq = ((command & 0x0C) == 0x04) && (status_reg & 0x10); // transmit IRQ when TC = 01
		bool dtr = (command & 0x01) != 0;
		irq = dtr && (rx_irq || tx_irq);
		if (irq) status_reg |= 0x80; else status_reg &= 0x7F;
	}

	// move the next byte from the line to the receive data register
	void fill_rx() {
		if (!rx_full && line) {
			uint8_t b;
			if (line->rxToCpu(b)) {
				rx_data = b & word_mask();
				rx_full = true;
				status_reg |= 0x08;
			}
		}
	}

public:

	bool echo_stdout = false;

	SuperSerialCard() {
		memset(rom, 0, sizeof(rom));
	}

	int init(const char *rom_filename, ISerialEndpoint *endpoint) {
		line = endpoint;
		printf("Loading rom: %s\n", rom_filename);
		FILE *f = fopen(rom_filename, "rb");
		if (!f) {
			fprintf(stderr, "SSC: can't find '%s' (Super Serial Card firmware 341-0065, 2KB). PR#%d/IN#%d won't work.\n", rom_filename, ssc_slot, ssc_slot);
			return -1;
		}
		rom_loaded = fread(rom, 1, sizeof(rom), f) == sizeof(rom);
		fclose(f);
		return rom_loaded ? 0 : -1;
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

	// called periodically by the main loop; now_ms = emulated time in ms
	void poll(uint64_t now_ms) {
		if (line) line->poll(now_ms);
		fill_rx();
		update_irq();
	}

	void transmit(uint8_t v) {
		v &= word_mask();
		if (line) line->txFromCpu(v);
		if (echo_stdout) {
			fputc(v & 0x7F, stdout);
			fflush(stdout);
		}
	}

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
		case 0x2: { // SW2: 1 stop bit, 7 data bits, no parity, no auto LF; bit0 = CTS (active low)
			// 7 data bits: the firmware programs the 6551 for 7 bits, so the Apple
			// characters (bit 7 set) arrive at the modem as plain ASCII ("AT...")
			bool cts = line ? line->cts() : true;
			return (uint8_t)(0x20 | 0x02 | (cts ? 0 : 1));
		}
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
			// DSR and DCD are kept active (like a modem set to AT&C0): the SSC firmware
			// waits for them before sending, and the AT commands must reach the modem
			// before there is a carrier. The carrier is reported by the modem with the
			// CONNECT / NO CARRIER messages.
			uint8_t st = status_reg & 0x9F;
			st |= 0x10; // transmitter always empty
			uint8_t r = st;
			// reading the status clears the IRQ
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
