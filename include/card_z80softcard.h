#pragma once
#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include "z80.h"

// Microsoft Z80 SoftCard Emulator
// by Augusto Baffa dec 2026
//
// The SoftCard has a Z80 that shares the Apple II bus with the 6502. Only one
// CPU runs at a time: writing to any address of $Cn00-$CnFF (n = slot) switches
// between them. From the Z80 side the same switch is at $En00.
//
// Z80 address -> Apple (6502) address
//   $0000-$AFFF  ->  $1000-$BFFF
//   $B000-$DFFF  ->  $D000-$FFFF   (ROM / language card)
//   $E000-$EFFF  ->  $C000-$CFFF   (I/O and slot ROMs)
//   $F000-$FFFF  ->  $0000-$0FFF
//
// The Z80 runs at ~2.04 MHz, i.e. about 2 Z80 T-states for each 6502 cycle.

int z80softcard_slot = 4;
bool card_z80softcard = true;

// memory access is done through the Apple II bus (main.cpp)
extern uint8_t read6502(uint16_t address);
extern void write6502(uint16_t address, uint8_t value);

class Z80SoftCard {

private:
	z80 cpu;
	bool active = false;   // true when the Z80 owns the bus
	unsigned long tstate_rest = 0;

	static uint16_t map_address(uint16_t addr) {
		switch (addr >> 12) {
		case 0xB: case 0xC: case 0xD:
			return (uint16_t)(addr + 0x2000);   // B000-DFFF -> D000-FFFF
		case 0xE:
			return (uint16_t)(addr - 0x2000);   // E000-EFFF -> C000-CFFF
		case 0xF:
			return (uint16_t)(addr - 0xF000);   // F000-FFFF -> 0000-0FFF
		default:
			return (uint16_t)(addr + 0x1000);   // 0000-AFFF -> 1000-BFFF
		}
	}

	static uint8_t z80_read(void *userdata, uint16_t addr) {
		(void)userdata;
		return read6502(map_address(addr));
	}

	static void z80_write(void *userdata, uint16_t addr, uint8_t val) {
		(void)userdata;
		write6502(map_address(addr), val);
	}

	static uint8_t z80_in(z80 *z, uint8_t port) {
		(void)z; (void)port;
		return 0xFF;
	}

	static void z80_out(z80 *z, uint8_t port, uint8_t val) {
		(void)z; (void)port; (void)val;
	}

public:

	Z80SoftCard() {
		reset();
	}

	void reset() {
		z80_init(&cpu);
		cpu.read_byte = z80_read;
		cpu.write_byte = z80_write;
		cpu.port_in = z80_in;
		cpu.port_out = z80_out;
		cpu.userdata = this;
		active = false;
		tstate_rest = 0;
	}

	bool is_active() { return active; }

	// any write to $Cn00-$CnFF (IOSEL) toggles the active CPU
	void toggle() {
		active = !active;
	}

	// run one Z80 instruction; returns the number of 6502 cycles used
	int step() {
		unsigned long before = cpu.cyc;
		z80_step(&cpu);
		unsigned long t = cpu.cyc - before + tstate_rest;
		int cycles = (int)(t / 2);
		tstate_rest = t % 2;
		return cycles;
	}

	uint16_t get_pc() { return cpu.pc; }
};
