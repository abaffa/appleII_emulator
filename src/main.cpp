//
// main.cpp
//
////// BEGIN LICENSE NOTICE//////
//
//Apple][+ Emulator
//
//Copyright(C) 2023 Augusto Baffa, (baffa-6502.baffasoft.com.br)
//
//This program is free software; you can redistribute it and/or modify it under the terms of the GNU General Public License as published by the Free Software Foundation; either version 2 of the License, or (at your option) any later version.
//
//This program is distributed in the hope that it will be useful, but WITHOUT ANY WARRANTY; without even the implied warranty of MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.See the GNU General Public License for more details.
//
//You should have received a copy of the GNU General Public License along with this program; if not, write to the Free Software Foundation, Inc., 51 Franklin Street, Fifth Floor, Boston, MA 02110 - 1301, USA.
//
////// END LICENSE NOTICE//////
//
// Slot configuration (Apple ][+ 48K)
//
//   slot 0  Saturn 128K RAM Board
//   slot 2  Super Serial Card + ESP WiFi modem (Hayes AT over TCP)
//   slot 3  Videx Videoterm (80 columns)
//   slot 4  Microsoft Z80 SoftCard            (-mb4: Mockingboard here, no Z80)
//   slot 5  Mockingboard                      (-mb4: empty)
//   slot 6  Disk II interface, drive 1 and drive 2
//   slot 7  ProDOS ROM drive (GamesWithFirmware.po) - when no disk is in drive 1
//

#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <fcntl.h>
#include <signal.h>
#include <time.h>
#include <errno.h>
#include <string>
#include <deque>
#include "6502.h"
#include "config.h"

#include "SDL2/SDL.h"

#ifdef _MSC_VER
#include <windows.h>
#endif

using namespace std;

#include "card_saturn_mem.h"
#include "card_videx.h"
#include "card_prodos.h"
#include "card_diskii.h"
#include "card_ssc.h"
#include "esp_modem.h"
#include "card_mockingboard.h"
#include "card_z80softcard.h"
#include "apple_audio.h"

VidexCard videxcard;
SaturnCard saturncard;
ProdosCard prodoscard;
DiskIICard diskiicard;
SuperSerialCard ssccard;
EspModem *modem = NULL;          // ESP WiFi modem (Baffa 2+ emulator) on the SSC serial port
MockingboardCard mockingboardcard;
Z80SoftCard z80card;
AppleAudio audio;

static uint8_t rom[0x10000];	/* Covers the banked card */
static uint8_t ram[0x10000];	/* Covers the banked card */
static uint8_t video_rom[0x800];

#define VIDEO_ROM  0

// Apple ][+ timing: 14.31818 MHz / 14 (with the long cycle every line)
#define CPU_CLOCK          1020484.0
#define CYCLES_PER_LINE    65
#define LINES_PER_FRAME    262
#define CYCLES_PER_FRAME   (CYCLES_PER_LINE * LINES_PER_FRAME)   // 17030 -> 59.92 Hz

static volatile int done;

#define TRACE_RAM	1
#define TRACE_IO	2
#define TRACE_IRQ	4
#define TRACE_UNK	8
#define TRACE_ROM	16
#define TRACE_SLOT	32
#define TRACE_CPU	128

static int trace = 0;

static bool shift = false;
static bool ctrl = false;

bool DEV_SEL_SLOTS[8];
bool IO_SEL_SLOTS[8];

bool text_mode = true;
bool mix_mode = false;
bool video_page2 = false;
bool hires_mode = false;
bool annunciator[4] = { false, false, false, false };

int blink = 0;
uint8_t lastchar = 0;          // keyboard data latch ($C000), bit 7 = strobe
bool INH = true;
bool IOSLOTS = false;
bool F12_15 = false;

int c8_slot = -1;              // slot that owns the $C800-$CFFF expansion ROM space

// paddles / buttons
uint8_t paddle[4] = { 127, 127, 127, 127 };
bool button[3] = { false, false, false };
uint64_t paddle_trigger = 0;
SDL_Joystick *joystick = NULL;

bool monochrome = false;
bool warp = false;
bool headless = false;

std::deque<uint8_t> key_queue;     // pasted / injected text
int key_queue_delay = 0;

const char *filename = "appleIIp.rom";

#if VIDEO_ROM == 0
//char *video_filename = "appleII_video.rom";
const char *video_filename = "appleII_video_small.rom";
#elif VIDEO_ROM == 1
const char *video_filename = "appleII_videoiie.rom";
#endif

const char *drive_filename = "GamesWithFirmware.po";
//char *drive_filename = "BlankDriveWithFirmware.po";

const char *disk2_rom_filename = "disk2.rom";
const char *ssc_rom_filename = "ssc.rom";
const char *videx_rom_filename = "videx_firmware.rom";
const char *videx_chars_filename = "videx_chars.rom";
const char *disk_filename[2] = { NULL, NULL };

// ---------------------------------------------------------------------------
// Framebuffer: 640x432
//   Apple 40 col / graphics: 280x192 pixels, each one drawn 2x2, at (40,24)
//   Videx 80 col: 80x24 chars of 8x9 pixels (640x216), lines drawn twice
// ---------------------------------------------------------------------------
#define FB_WIDTH   640
#define FB_HEIGHT  432
#define FB_APPLE_X 40
#define FB_APPLE_Y 24

static uint32_t framebuffer[FB_HEIGHT][FB_WIDTH];

static const uint32_t lores_palette[16] = {
	0xFF000000, // 0 black
	0xFFE31E60, // 1 magenta
	0xFF604EBD, // 2 dark blue
	0xFFFF44FD, // 3 purple
	0xFF00A360, // 4 dark green
	0xFF9C9C9C, // 5 grey 1
	0xFF14CFFD, // 6 medium blue
	0xFFD0C3FF, // 7 light blue
	0xFF607203, // 8 brown
	0xFFFF6A3C, // 9 orange
	0xFF9C9C9C, // 10 grey 2
	0xFFFFA0D0, // 11 pink
	0xFF14F53C, // 12 light green
	0xFFD0DD8D, // 13 yellow
	0xFF72FFD0, // 14 aqua
	0xFFFFFFFF  // 15 white
};

#define COLOR_BLACK  0xFF000000
#define COLOR_WHITE  0xFFFFFFFF
#define COLOR_VIOLET lores_palette[3]
#define COLOR_GREEN  lores_palette[12]
#define COLOR_BLUE   lores_palette[6]
#define COLOR_ORANGE lores_palette[9]

static uint32_t text_color = COLOR_WHITE;

// ---------------------------------------------------------------------------

char convert_ascii(char _key, bool ctrl, bool shift) {

	uint8_t key = (uint8_t)_key;
	(void)shift;

	// the Apple ][+ keyboard only has upper case letters
	if (key >= 0x61 && key <= 0x7a) key -= 0x20;

	if (ctrl && (key >= 0x40 && key <= 0x5F))  key -= 0x40;

	return (char)((key & 0x7f) | 0x80);
}

static void put_key(uint8_t key) {
	lastchar = key | 0x80;
}

// Apple pixel (2x2)
static inline void plot(int x, int y, uint32_t color) {
	uint32_t *p = &framebuffer[FB_APPLE_Y + y * 2][FB_APPLE_X + x * 2];
	p[0] = color; p[1] = color;
	p += FB_WIDTH;
	p[0] = color; p[1] = color;
}

// 80 column char line (8 pixels at 1x2)
void display_bit_80col(int x, int y, unsigned char b, int bit_y) {
	int py = (y * 9 + bit_y) * 2;
	if (py >= FB_HEIGHT) return;
	uint32_t *p = &framebuffer[py][x * 8];
	for (int bit_x = 0; bit_x < 8; bit_x++) {
		uint32_t c = (b & (0x80 >> bit_x)) ? text_color : COLOR_BLACK;
		p[bit_x] = c;
		p[bit_x + FB_WIDTH] = c;
	}
}

// 40 column char line (7 Apple pixels)
void display_bit_ii(int x, int y, unsigned char b, int bit_y) {
	for (int bit_x = 0; bit_x < 7; bit_x++) {
		uint32_t c = (b & (0x40 >> bit_x)) ? text_color : COLOR_BLACK;
		plot(x * 7 + bit_x, y * 8 + bit_y, c);
	}
}

/* We do this in the 6502 loop instead. Provide a dummy for the device models */
void recalc_interrupts(void)
{
}

void reset_DEV_sel_slots() {
	for (int i = 0; i < 8; i++) DEV_SEL_SLOTS[i] = false;
}

// $C080-$C0FF: DEVSEL of slots 0-7
void set_dev_sel_slots(uint16_t addr) {

	if ((addr >> 7) & 1) {
		int slot = (addr >> 4) & 0b111;
		DEV_SEL_SLOTS[slot] = true;
		if (trace & TRACE_SLOT) fprintf(stderr, "DEV_SEL_SLOTS [%d]\n", slot);
	}
}

void reset_io_sel_slots() {
	for (int i = 0; i < 8; i++) IO_SEL_SLOTS[i] = false;
}

// $C000-$C7FF: IO_SEL_SLOTS[0] = internal I/O ($C000-$C0FF), [1..7] = slot ROMs $Cn00-$CnFF
void set_io_sel_slots(uint16_t addr) {

	int slot = (addr >> 8) & 0b111;
	IO_SEL_SLOTS[slot] = true;
	if (slot == 0)
		set_dev_sel_slots(addr);
	else if (trace & TRACE_SLOT)
		fprintf(stderr, "IO_SEL_SLOTS [%d]\n", slot);
}

// ---------------------------------------------------------------------------
// Video scanner / floating bus
// ---------------------------------------------------------------------------
static uint16_t text_address(int row, int col, bool page2) {
	return (uint16_t)((page2 ? 0x800 : 0x400) + 0x80 * (row % 8) + 0x28 * (row / 8) + col);
}

static uint16_t hires_address(int line, int col, bool page2) {
	return (uint16_t)((page2 ? 0x4000 : 0x2000) + 0x400 * (line % 8) + 0x80 * ((line / 8) % 8) + 0x28 * (line / 64) + col);
}

// value read from an empty I/O location: the byte the video scanner is fetching
uint8_t floating_bus() {
	uint64_t c = getclockticks() % CYCLES_PER_FRAME;
	int line = (int)(c / CYCLES_PER_LINE);
	int h = (int)(c % CYCLES_PER_LINE) - 25;
	if (h < 0) h = 0;
	if (h > 39) h = 39;
	if (line >= 192) line = line % 64 + 128; // vertical blanking: the scanner keeps counting
	bool graphics_hires = !text_mode && hires_mode && !(mix_mode && line >= 160);
	uint16_t a = graphics_hires ? hires_address(line, h, video_page2) : text_address(line / 8, h, video_page2);
	return ram[a];
}

// ---------------------------------------------------------------------------
// Internal I/O $C000-$C07F (reads and writes do the same thing on the soft switches)
// ---------------------------------------------------------------------------
uint8_t apple_io(uint16_t addr, bool write, uint8_t val) {
	(void)val;
	uint8_t r = floating_bus();

	switch ((addr >> 4) & 0x07) {
	case 0x0: // $C000 keyboard
		r = lastchar;
		break;
	case 0x1: // $C010 clear keyboard strobe
		lastchar &= 0x7F;
		r = (r & 0x7F) | (lastchar & 0x80);
		break;
	case 0x2: // $C020 cassette output
		break;
	case 0x3: // $C030 speaker
		audio.speaker_toggle(getclockticks());
		break;
	case 0x4: // $C040 utility strobe
		break;
	case 0x5: // $C050-$C05F soft switches / annunciators
		switch (addr & 0x0F) {
		case 0x0: text_mode = false; break;
		case 0x1: text_mode = true; break;
		case 0x2: mix_mode = false; break;
		case 0x3: mix_mode = true; break;
		case 0x4: video_page2 = false; break;
		case 0x5: video_page2 = true; break;
		case 0x6: hires_mode = false; break;
		case 0x7: hires_mode = true; break;
		default: {
			int an = ((addr & 0x0F) - 8) >> 1;
			annunciator[an] = (addr & 1) != 0;
			// Videx soft video switch is driven by AN0 ($C058 = 40 col / $C059 = 80 col)
			if (an == 0 && card_videx) card_videx_80col = annunciator[0];
			break;
		}
		}
		break;
	case 0x6: { // $C060-$C06F cassette in / buttons / paddles
		int n = addr & 0x07;
		r &= 0x7F;
		switch (n) {
		case 0x0: // cassette input
			break;
		case 0x1: case 0x2:
			if (button[n - 1]) r |= 0x80;
			break;
		case 0x3: // button 2 / shift key mod (low when shift is pressed)
			if (button[2] || !shift) r |= 0x80;
			break;
		default: { // $C064-$C067 paddles
			int p = n - 4;
			if (getclockticks() - paddle_trigger < (uint64_t)paddle[p] * 11) r |= 0x80;
			break;
		}
		}
		break;
	}
	case 0x7: // $C070 paddle trigger
		paddle_trigger = getclockticks();
		break;
	}
	(void)write;
	return r;
}

// ---------------------------------------------------------------------------
// Bus
// ---------------------------------------------------------------------------
uint8_t read6502(uint16_t addr)
{
	uint8_t r = 0;

	if (addr < 0xC000)
		return ram[addr];

	IOSLOTS = false;
	F12_15 = false;

	reset_io_sel_slots();
	reset_DEV_sel_slots();

	switch ((addr >> 11) & 0b111) {
	case 0: //ioslots 0xC000-C7FFF
		F12_15 = true;
		set_io_sel_slots(addr);
		r = floating_bus();

		// IOSEL (0xC000-C07F - internal I/O)
		if (IO_SEL_SLOTS[0] && ((addr >> 7) & 1) == 0) {
			r = apple_io(addr, false, 0);
			break;
		}

		//IOSEL

		// IOSEL (0xC200-C2FF - slot 2)
		if (card_ssc && IO_SEL_SLOTS[ssc_slot]) {
			r = ssccard.getRomIoSel(addr);
			c8_slot = ssc_slot;
		}

		// IOSEL (0xC300-C3FFF - slot 3)
		if (card_videx && IO_SEL_SLOTS[videx_slot]) {
			r = videxcard.getRomIoSel(addr & 0x1FF);
			card_videx_mem_on = true;
			c8_slot = videx_slot;
		}

		// IOSEL (0xC500-C5FF - slot 5 or 4)
		if (card_mockingboard && IO_SEL_SLOTS[mockingboard_slot]) r = mockingboardcard.read(addr, getclockticks());

		// IOSEL (0xC600-C6FF - slot 6)
		if (card_diskii && IO_SEL_SLOTS[diskii_slot]) r = diskiicard.getRomIoSel(addr);

		//DEVSEL

		// DEVSEL (0xC080-C08F - slot 0)
		if (card_saturn && DEV_SEL_SLOTS[saturn_slot]) saturncard.swap_bank(addr, ram);

		// DEVSEL (0xC0A0-C0AF - slot 2)
		if (card_ssc && DEV_SEL_SLOTS[ssc_slot]) r = ssccard.read(addr);

		// DEVSEL (0xC0B0-C0BF - slot 3)
		if (card_videx && DEV_SEL_SLOTS[videx_slot]) r = videxcard.getC0SLOTX(addr);

		// DEVSEL (0xC0E0-C0EF - slot 6)
		if (card_diskii && DEV_SEL_SLOTS[diskii_slot]) {
			uint8_t v = diskiicard.io(addr, false, 0, getclockticks());
			if (!(addr & 1)) r = v;
		}

		// IOSEL (0xC700-C7FF - slot 7)
		// DEVSEL (0xC0F0-C0FF - slot 7)
		if (card_prodos && (IO_SEL_SLOTS[drive_slot] || DEV_SEL_SLOTS[drive_slot])) r = prodoscard.read(addr, IO_SEL_SLOTS[drive_slot], DEV_SEL_SLOTS[drive_slot]);

		break;

	case 1:// !I/O_STB 0xC800-CFFFF
		IOSLOTS = true;
		r = floating_bus();

		// !I/O_STB (0xC800-CFFF)
		if (c8_slot == ssc_slot && card_ssc) {
			r = ssccard.getSLOTC8XX(addr);
		}
		else if (c8_slot == videx_slot && card_videx && card_videx_mem_on) {
			if (addr <= 0xCDFF)
				r = videxcard.getSLOTC8XX(addr & 0x7ff);   // 0x0800 at CC00-CDFF in 4 banks of 0x1FF
		}

		// any access to $CFFF releases the expansion ROM space
		if (addr == 0xCFFF) {
			c8_slot = -1;
			card_videx_mem_on = false;
		}
		break;

	default: // 0xD000-0xFFFF
		if (card_saturn) INH = saturncard.INH(addr, true);
		if (INH) {	// READ ROM FROM COMPUTER ROM
			r = rom[addr];
			if (trace & TRACE_ROM)
				fprintf(stderr, "ROM [R] %04X = %02X\n", addr, r);
		}
		else if (card_saturn) {		// READ ROM FROM SATURN MEM
			r = saturncard.mem_read(addr);
		}
		break;
	}
	return r;
}

uint8_t read6502_debug(uint16_t addr)
{
	if (addr < 0xC000 || addr >= 0xD000) return read6502(addr);
	return 0xFF; // don't trigger I/O
}

void write6502(uint16_t addr, uint8_t val)
{
	if (addr < 0xC000) {
		if (trace & TRACE_RAM) {
			if (addr > 0x0400 && addr < 0x0c00)
				fprintf(stderr, "RAM [W]: %04X = %02X %c\n", addr, val, val);
		}
		ram[addr] = val;
		return;
	}

	reset_io_sel_slots();
	reset_DEV_sel_slots();

	switch ((addr >> 11) & 0b111) { // C00X-FFFX
	case 0: //ioslots 0xC000-C7FF
		F12_15 = true;
		set_io_sel_slots(addr);

		// (0xC000-C07F - internal I/O)
		if (IO_SEL_SLOTS[0] && ((addr >> 7) & 1) == 0) {
			apple_io(addr, true, val);
			break;
		}

		// IOSEL

		// IOSEL (0xC200-C2FF - slot 2)
		if (card_ssc && IO_SEL_SLOTS[ssc_slot]) c8_slot = ssc_slot;

		// IOSEL (0xC300-C3FFF - slot 3)
		if (card_videx && IO_SEL_SLOTS[videx_slot]) {
			card_videx_mem_on = true;
			c8_slot = videx_slot;
		}

		// IOSEL (0xC400-C4FF - slot 4): any write switches between the 6502 and the Z80
		if (card_z80softcard && IO_SEL_SLOTS[z80softcard_slot]) {
			z80card.toggle();
			halt6502 = z80card.is_active();
		}

		// IOSEL (0xC500-C5FF - slot 5 or 4)
		if (card_mockingboard && IO_SEL_SLOTS[mockingboard_slot]) mockingboardcard.write(addr, val, getclockticks());

		// DEVSEL

		// DEVSEL (0xC080-C08F - slot 0)
		if (card_saturn && DEV_SEL_SLOTS[saturn_slot]) saturncard.swap_bank(addr, ram);

		// DEVSEL (0xC0A0-C0AF - slot 2)
		if (card_ssc && DEV_SEL_SLOTS[ssc_slot]) ssccard.write(addr, val);

		// DEVSEL (0xC0B0-C0BF - slot 3)
		if (card_videx && DEV_SEL_SLOTS[videx_slot])  videxcard.putC0SLOTX(addr, val);

		// DEVSEL (0xC0E0-C0EF - slot 6)
		if (card_diskii && DEV_SEL_SLOTS[diskii_slot]) diskiicard.io(addr, true, val, getclockticks());

		// IOSEL (0xC700-C7FF - slot 7)
		// DEVSEL (0xC0F0-C0FF - slot 7)
		if (card_prodos && (IO_SEL_SLOTS[drive_slot] || DEV_SEL_SLOTS[drive_slot])) prodoscard.write(addr, val, IO_SEL_SLOTS[drive_slot], DEV_SEL_SLOTS[drive_slot]);

		break;
	case 1:// !I/O_STB 0xC800-CFFFF

		// !I/O_STB (0xC800-CFFF)
		if (c8_slot == videx_slot && card_videx && card_videx_mem_on) {
			if (addr >= 0xC800 && addr <= 0xCDFF) {
				videxcard.putSLOTC8XX(addr - 0xC800, val);   // 0x0800 at CC00-CDFF in 4 banks of 0x1FF
			}
		}

		if (addr == 0xCFFF) {
			c8_slot = -1;
			card_videx_mem_on = false;
		}
		break;

	default: // 0xD000-0xFFFF
		if (card_saturn) {
			INH = saturncard.INH(addr, false);
			if (!INH) {	// WRITE ROM TO SATURN MEM
				saturncard.mem_write(addr, val);
			}
		}
		break;
	}
}

// called after every 6502 instruction
static void irqnotify(void)
{
	bool irq = false;
	if (card_mockingboard && mockingboardcard.irq_pending(getclockticks())) irq = true;
	if (card_ssc && ssccard.irq_pending()) irq = true;
	if (irq)
		irq6502();
}

// run the machine for 'cycles' 6502 cycles (the Z80 runs while it owns the bus)
static void run_cycles(uint64_t cycles) {
	uint64_t target = getclockticks() + cycles;
	while (getclockticks() < target && !done) {
		if (card_z80softcard && z80card.is_active()) {
			halt6502 = true;
			int c = z80card.step();
			waitstates(c > 0 ? c : 1);
			if (!z80card.is_active()) halt6502 = false;
		}
		else {
			halt6502 = false;
			exec6502(target - getclockticks());
		}
	}
}

// ---------------------------------------------------------------------------
// Video rendering
// ---------------------------------------------------------------------------
void draw_text(int row, bool page2, bool flash_on) {
	for (int col = 0; col < 40; col++) {
		uint8_t code = ram[text_address(row, col, page2)];
		bool inverse = code < 0x40 || (code < 0x80 && flash_on);
		for (int line = 0; line < 8; line++) {
			uint8_t bits = video_rom[code * 8 + line];
			display_bit_ii(col, row, inverse ? (uint8_t)~bits : bits, line);
		}
	}
}

void draw_gr(int row, bool page2) {
	for (int col = 0; col < 40; col++) {
		uint8_t code = ram[text_address(row, col, page2)];
		uint32_t top = lores_palette[code & 0x0F];
		uint32_t bottom = lores_palette[code >> 4];
		if (monochrome) {
			top = (code & 0x0F) ? text_color : COLOR_BLACK;
			bottom = (code >> 4) ? text_color : COLOR_BLACK;
		}
		for (int line = 0; line < 8; line++)
			for (int x = 0; x < 7; x++)
				plot(col * 7 + x, row * 8 + line, line < 4 ? top : bottom);
	}
}

void draw_hgr_line(int line, bool page2) {
	uint8_t bits[282];
	uint8_t pal[280];
	bits[0] = bits[281] = 0;
	for (int col = 0; col < 40; col++) {
		uint8_t b = ram[hires_address(line, col, page2)];
		for (int i = 0; i < 7; i++) {
			bits[1 + col * 7 + i] = (b >> i) & 1;
			pal[col * 7 + i] = b >> 7;
		}
	}

	for (int x = 0; x < 280; x++) {
		uint32_t c = COLOR_BLACK;
		uint8_t on = bits[x + 1];
		uint8_t left = bits[x], right = bits[x + 2];
		if (monochrome) {
			c = on ? text_color : COLOR_BLACK;
		}
		else if (on) {
			if (left || right) c = COLOR_WHITE;
			else if (x & 1) c = pal[x] ? COLOR_ORANGE : COLOR_GREEN;
			else c = pal[x] ? COLOR_BLUE : COLOR_VIOLET;
		}
		else if (left && right) {
			// a single black pixel between two colored ones takes their color
			int n = x - 1;
			if (n & 1) c = pal[n] ? COLOR_ORANGE : COLOR_GREEN;
			else c = pal[n] ? COLOR_BLUE : COLOR_VIOLET;
		}
		plot(x, line, c);
	}
}

void draw_videx(int frame) {
	for (int i = 0; i < FB_HEIGHT; i++)
		for (int j = 0; j < FB_WIDTH; j++)
			framebuffer[i][j] = COLOR_BLACK;

	// cursor: reg 10 bit 6 = blink, bit 5 = blink rate (or no cursor when not blinking)
	bool cursor_visible;
	if (videxcard.videx_blink_cursor)
		cursor_visible = videxcard.videx_blink_mode ? ((frame >> 4) & 1) : ((frame >> 3) & 1);
	else
		cursor_visible = !videxcard.videx_blink_mode;

	for (int crow = 0; crow < 24; crow++) {
		for (int ccol = 0; ccol < 80; ccol++) {
			uint8_t vkeycode = videxcard.getCSLOTXX(ccol, crow);
			bool has_cursor = cursor_visible && videxcard.isCursorPosition(ccol, crow);
			for (int i = 0; i < 9; i++) {
				uint8_t video_bits = videxcard.getVideoBits(vkeycode, i);
				if (has_cursor && videxcard.videx_upperSLOT <= i && videxcard.videx_lowerSLOT >= i)
					video_bits = ~video_bits;
				display_bit_80col(ccol, crow, video_bits, i);
			}
		}
	}
}

// the Videx soft video switch shows the 80 column card when AN0 is on and the
// Apple is in text mode (graphics always come from the Apple video)
static bool videx_display() {
	return card_videx && card_videx_80col && text_mode;
}

void render_screen(int frame) {
	if (videx_display()) {
		draw_videx(frame);
		return;
	}

	for (int i = 0; i < FB_HEIGHT; i++)
		for (int j = 0; j < FB_WIDTH; j++)
			framebuffer[i][j] = 0xFF101010;  // border

	bool flash_on = ((frame / 16) & 1) != 0;   // ~1.9 Hz

	if (text_mode) {
		for (int row = 0; row < 24; row++) draw_text(row, video_page2, flash_on);
	}
	else if (!hires_mode) {
		for (int row = 0; row < 24; row++) {
			if (mix_mode && row >= 20) draw_text(row, video_page2, flash_on);
			else draw_gr(row, video_page2);
		}
	}
	else {
		int lines = mix_mode ? 160 : 192;
		for (int line = 0; line < lines; line++) draw_hgr_line(line, video_page2);
		if (mix_mode)
			for (int row = 20; row < 24; row++) draw_text(row, video_page2, flash_on);
	}
}

// text screen as ASCII (tests / debug)
void dump_text_screen(FILE *f) {
	if (videx_display()) {
		for (int row = 0; row < 24; row++) {
			char line[81];
			for (int col = 0; col < 80; col++) {
				uint8_t c = videxcard.getCSLOTXX(col, row) & 0x7F;
				line[col] = (c >= 0x20 && c < 0x7F) ? (char)c : ' ';
			}
			line[80] = 0;
			fprintf(f, "|%s|\n", line);
		}
		return;
	}
	for (int row = 0; row < 24; row++) {
		char line[41];
		for (int col = 0; col < 40; col++) {
			uint8_t c = ram[text_address(row, col, video_page2)] & 0x7F;
			if (c < 0x20) c += 0x40;
			line[col] = (c >= 0x20 && c < 0x7F) ? (char)c : ' ';
		}
		line[40] = 0;
		fprintf(f, "|%s|\n", line);
	}
}

int save_screenshot(const char *file) {
	SDL_Surface *s = SDL_CreateRGBSurfaceFrom(framebuffer, FB_WIDTH, FB_HEIGHT, 32, FB_WIDTH * 4,
		0x00FF0000, 0x0000FF00, 0x000000FF, 0xFF000000);
	if (!s) return -1;
	int r = SDL_SaveBMP(s, file);
	SDL_FreeSurface(s);
	return r;
}

// ---------------------------------------------------------------------------

int load_file(const char *filename, uint8_t *dest, size_t max) {
	printf("Loading rom: %s\n", filename);
	FILE* f = fopen(filename, "rb");
	if (!f)
	{
		printf("Failed to open the file %s\n", filename);
		return -1;
	}
	fseek(f, 0, SEEK_END);
	long size = ftell(f);
	fseek(f, 0, SEEK_SET);
	if ((size_t)size > max) size = (long)max;
	size_t res = fread(dest, 1, size, f);
	fclose(f);
	if (res != (size_t)size)
	{
		printf("Failed to read from file %s\n", filename);
		return -1;
	}
	return (int)size;
}

int init_rom(const char* filename) {
	// appleIIp.rom is a 64K image with the ROM at $D000-$FFFF;
	// a 12K file (D000-FFFF) is also accepted
	uint8_t buf[0x10000];
	int size = load_file(filename, buf, sizeof(buf));
	if (size < 0) return -1;
	if (size == 0x3000)
		memcpy(&rom[0xD000], buf, 0x3000);
	else if (size == 0x10000)
		memcpy(&rom[0x0000], buf, 0x10000);
	else
		memcpy(&rom[0x10000 - size], buf, size);
	return 0;
}

int init_videorom(const char* video_filename) {
	int size = load_file(video_filename, video_rom, sizeof(video_rom));
	return size < 0 ? -1 : 0;
}

// RESET key
void reset() {
	if (card_videx) videxcard.reset();
	if (card_saturn) saturncard.reset();
	if (card_ssc) ssccard.reset();
	if (card_mockingboard) mockingboardcard.reset(getclockticks());
	if (card_z80softcard) z80card.reset();
	if (card_diskii) diskiicard.reset();
	c8_slot = -1;
	halt6502 = false;
	reset6502();
}

// power off / on
void power_cycle() {
	memset(ram, 0, sizeof(ram));
	text_mode = true; mix_mode = false; video_page2 = false; hires_mode = false;
	for (int i = 0; i < 4; i++) annunciator[i] = false;
	card_videx_80col = false;
	lastchar = 0;
	reset();
}

static void print_help() {
	printf(
		"\nAppleII+ Emulator\n"
		"usage: main [options]\n"
		"  -rom <file>        system ROM (default appleIIp.rom)\n"
		"  -video <file>      character ROM (default appleII_video_small.rom)\n"
		"  -d1 <file>         Disk II drive 1 (slot 6) .dsk .do .po .nib\n"
		"  -d2 <file>         Disk II drive 2 (slot 6)\n"
		"  -disk2rom <file>   Disk II boot PROM (default disk2.rom)\n"
		"  -s7 <file>         ProDOS ROM drive image in slot 7 (default GamesWithFirmware.po)\n"
		"  -nos7              remove the ProDOS ROM drive from slot 7\n"
		"  -mb4               Mockingboard in slot 4 (removes the Z80 SoftCard, slot 5 empty)\n"
		"  -noz80 -nomb -nossc -novidex -nosaturn   remove a card\n"
		"  -sscrom <file>     Super Serial Card firmware (default ssc.rom)\n"
		"  -modem-listen <n>  the modem on the Super Serial Card accepts incoming TCP\n"
		"                     calls on port n (RING, answer with ATA or ATS0=1)\n"
		"  -mono              monochrome monitor\n"
		"  -warp              run as fast as possible\n"
		"  -nosound           no audio\n"
		"  -scale <n>         window scale (default 2)\n"
		"\n"
		"  test / automation:\n"
		"  -headless          no window and no sound\n"
		"  -frames <n>        stop after n frames (60 per second)\n"
		"  -type <text>       type the text (\\n = RETURN) after -typeat frames\n"
		"  -typeat <n>        frame where typing starts (default 120)\n"
		"  -dump              print the text screen when finished\n"
		"  -screenshot <bmp>  save the screen when finished\n"
		"  -serialecho        copy the serial card output to stdout\n"
		"  -wav <file>        record the sound to a .wav file\n"
		"  -trace <n>         print every 6502 instruction from frame n on (stderr)\n"
		"\n"
		"keys:\n"
		"  Ctrl+F12 / Ctrl+Del   RESET          Ctrl+Shift+F12  power off/on\n"
		"  F9   color/mono       F10  fullscreen      F11  warp speed\n"
		"  Shift+Insert   paste the clipboard   Alt keys   paddle buttons\n"
		"  drop a disk image on the window: drive 1 (hold Shift: drive 2)\n\n");
}

static void queue_text(const char *s) {
	for (; *s; s++) {
		uint8_t c = (uint8_t)*s;
		if (c == '\\' && s[1] == 'n') { key_queue.push_back(0x0D); s++; continue; }
		if (c == '\n' || c == '\r') { if (c == '\n') key_queue.push_back(0x0D); continue; }
		if (c >= 0x61 && c <= 0x7A) c -= 0x20;
		if (c < 0x80) key_queue.push_back(c);
	}
}

static void update_title(SDL_Window *window) {
	if (!window) return;
	static std::string last;
	char t[512];
	snprintf(t, sizeof(t), "%s%s%s%s", EMULATOR_WINDOW_TITLE,
		warp ? " [WARP]" : "",
		(card_diskii && diskiicard.is_motor_on()) ? (diskiicard.get_active_drive() ? " [D2]" : " [D1]") : "",
		(card_z80softcard && z80card.is_active()) ? " [Z80]" : "");
	if (last != t) {
		SDL_SetWindowTitle(window, t);
		last = t;
	}
}

static uint64_t perf_now_us() {
	return (uint64_t)(SDL_GetPerformanceCounter() * 1000000.0 / SDL_GetPerformanceFrequency());
}

int main(int argc, char *argv[])
{
	int max_frames = -1;
	const char *type_text = NULL;
	int type_at = 120;
	bool dump = false;
	const char *screenshot = NULL;
	bool sound = true;
	bool s7_explicit = false, s7_off = false;
	int scale = 2;
	bool serial_echo = false;
	int modem_listen = 0;
	int trace_frame = -1;

	for (int i = 1; i < argc; i++) {
		const char *a = argv[i];
		bool has_next = i + 1 < argc;
		if (!strcmp(a, "-rom") && has_next) filename = argv[++i];
		else if (!strcmp(a, "-video") && has_next) video_filename = argv[++i];
		else if (!strcmp(a, "-d1") && has_next) disk_filename[0] = argv[++i];
		else if (!strcmp(a, "-d2") && has_next) disk_filename[1] = argv[++i];
		else if (!strcmp(a, "-disk2rom") && has_next) disk2_rom_filename = argv[++i];
		else if (!strcmp(a, "-s7") && has_next) { drive_filename = argv[++i]; s7_explicit = true; }
		else if (!strcmp(a, "-nos7")) s7_off = true;
		else if (!strcmp(a, "-mb4")) { mockingboard_slot = 4; card_z80softcard = false; }
		else if (!strcmp(a, "-noz80")) card_z80softcard = false;
		else if (!strcmp(a, "-nomb")) card_mockingboard = false;
		else if (!strcmp(a, "-nossc")) card_ssc = false;
		else if (!strcmp(a, "-novidex")) card_videx = false;
		else if (!strcmp(a, "-nosaturn")) card_saturn = false;
		else if (!strcmp(a, "-sscrom") && has_next) ssc_rom_filename = argv[++i];
		else if ((!strcmp(a, "-modem-listen") || !strcmp(a, "-port")) && has_next) modem_listen = atoi(argv[++i]);
		else if (!strcmp(a, "-mono")) monochrome = true;
		else if (!strcmp(a, "-warp")) warp = true;
		else if (!strcmp(a, "-nosound")) sound = false;
		else if (!strcmp(a, "-scale") && has_next) scale = atoi(argv[++i]);
		else if (!strcmp(a, "-headless")) headless = true;
		else if (!strcmp(a, "-frames") && has_next) max_frames = atoi(argv[++i]);
		else if (!strcmp(a, "-type") && has_next) type_text = argv[++i];
		else if (!strcmp(a, "-typeat") && has_next) type_at = atoi(argv[++i]);
		else if (!strcmp(a, "-dump")) dump = true;
		else if (!strcmp(a, "-screenshot") && has_next) screenshot = argv[++i];
		else if (!strcmp(a, "-serialecho")) serial_echo = true;
		else if (!strcmp(a, "-wav") && has_next) audio.wav_open(argv[++i]);
		else if (!strcmp(a, "-trace") && has_next) trace_frame = atoi(argv[++i]);
		else if (!strcmp(a, "-h") || !strcmp(a, "--help") || !strcmp(a, "-help")) { print_help(); return 0; }
		else if (a[0] != '-' && !disk_filename[0]) disk_filename[0] = a;   // main disk.dsk
		else { fprintf(stderr, "unknown option: %s\n", a); print_help(); return 1; }
	}
	if (scale < 1) scale = 1;

	// slot 7 ProDOS ROM drive: default boot device only when no floppy is in drive 1
	// (the autostart ROM boots the highest slot first)
	card_prodos = !s7_off && (s7_explicit || disk_filename[0] == NULL);

	///////////////////////////////////////////////////////////////////////////
	memset(&ram, 0, 0x10000 * sizeof(uint8_t));
	if (init_rom(filename) < 0) return 1;
	///////////////////////////////////////////////////////////////////////////
	if (init_videorom(video_filename) < 0) return 1;
	///////////////////////////////////////////////////////////////////////////
	if (card_prodos && prodoscard.init((char *)drive_filename) < 0) card_prodos = false;
	///////////////////////////////////////////////////////////////////////////
	if (card_videx) videxcard.card_videx_init(videx_rom_filename, videx_chars_filename);
	///////////////////////////////////////////////////////////////////////////
	if (card_diskii) {
		diskiicard.init(disk2_rom_filename);
		for (int d = 0; d < 2; d++)
			if (disk_filename[d]) diskiicard.insert(d, disk_filename[d]);
	}
	///////////////////////////////////////////////////////////////////////////
	if (card_ssc) {
		modem = new EspModem(modem_listen);
		ssccard.init(ssc_rom_filename, modem);
		printf("SSC slot %d: ESP modem (Hayes AT / TCP)", ssc_slot);
		if (modem_listen > 0) printf(", answering calls on TCP port %d", modem_listen);
		printf("\n");
		ssccard.echo_stdout = serial_echo;
	}
	///////////////////////////////////////////////////////////////////////////

	printf("\nSlots: 0=%s 2=%s 3=%s 4=%s 5=%s 6=%s 7=%s\n\n",
		card_saturn ? "Saturn 128K" : "-",
		card_ssc ? "Super Serial" : "-",
		card_videx ? "Videx Videoterm" : "-",
		card_z80softcard ? "Z80 SoftCard" : (card_mockingboard && mockingboard_slot == 4) ? "Mockingboard" : "-",
		(card_mockingboard && mockingboard_slot == 5) ? "Mockingboard" : "-",
		card_diskii ? "Disk II" : "-",
		card_prodos ? "ProDOS ROM drive" : "-");

	if (trace & TRACE_CPU)
		log_6502 = 1;

	init6502();
	reset();
	hookexternal(irqnotify);

	SDL_Window* window = NULL;
	SDL_Renderer* renderer = NULL;
	SDL_Texture* texture = NULL;

	if (!headless) {
		if (SDL_Init(SDL_INIT_VIDEO | SDL_INIT_JOYSTICK | SDL_INIT_TIMER) != 0) {
			fprintf(stderr, "SDL_Init: %s\n", SDL_GetError());
			return 1;
		}
		window = SDL_CreateWindow(
			EMULATOR_WINDOW_TITLE,
			SDL_WINDOWPOS_UNDEFINED,
			SDL_WINDOWPOS_UNDEFINED,
			FB_WIDTH * scale,
			FB_HEIGHT * scale,
			SDL_WINDOW_SHOWN | SDL_WINDOW_RESIZABLE
		);
		renderer = SDL_CreateRenderer(window, -1, SDL_RENDERER_ACCELERATED);
		if (!renderer) renderer = SDL_CreateRenderer(window, -1, 0);
		SDL_RenderSetLogicalSize(renderer, FB_WIDTH, FB_HEIGHT);
		texture = SDL_CreateTexture(renderer, SDL_PIXELFORMAT_ARGB8888, SDL_TEXTUREACCESS_STREAMING, FB_WIDTH, FB_HEIGHT);
		SDL_EventState(SDL_DROPFILE, SDL_ENABLE);
		SDL_StartTextInput();
		if (SDL_NumJoysticks() > 0) {
			joystick = SDL_JoystickOpen(0);
			if (joystick) printf("Joystick: %s\n", SDL_JoystickName(joystick));
		}
		if (sound) audio.init(true);
	}
	else {
		SDL_Init(SDL_INIT_TIMER);
	}
	mockingboardcard.set_rate(AUDIO_SAMPLE_RATE);
	audio.begin(getclockticks());

	if (type_text) queue_text(type_text);

	int frame = 0;
	float max_peak = 0;
	uint64_t next_frame_us = headless ? 0 : perf_now_us();
	const uint64_t frame_us = (uint64_t)(CYCLES_PER_FRAME * 1000000.0 / CPU_CLOCK);

	while (!done) {

		if (!headless) {
			SDL_Event event;
			while (SDL_PollEvent(&event)) {

				switch (event.type) {

				case SDL_QUIT:
					done = 1;
					break;

				case SDL_DROPFILE: {
					char *f = event.drop.file;
					if (card_diskii) diskiicard.insert(shift ? 1 : 0, f);
					SDL_free(f);
					break;
				}

				case SDL_TEXTINPUT: {
					if (ctrl) break;
					const char *t = event.text.text;
					if ((uint8_t)t[0] < 0x80 && t[0] >= 0x20)
						put_key((uint8_t)convert_ascii(t[0], false, shift));
					break;
				}

				case SDL_KEYDOWN: {
					SDL_Keycode key = event.key.keysym.sym;
					SDL_Keymod mod = SDL_GetModState();
					shift = (mod & KMOD_SHIFT) != 0;
					ctrl = (mod & KMOD_CTRL) != 0;

					if (key == SDLK_LALT) button[0] = true;
					else if (key == SDLK_RALT) button[1] = true;

					if ((key == SDLK_F12 || key == SDLK_DELETE || key == SDLK_PAUSE) && ctrl) {
						if (shift && key == SDLK_F12) power_cycle();
						else reset();
						break;
					}
					switch (key) {
					case SDLK_RETURN: case SDLK_KP_ENTER: put_key(0x0D); break;
					case SDLK_BACKSPACE: case SDLK_LEFT: put_key(0x08); break;
					case SDLK_RIGHT: put_key(0x15); break;
					case SDLK_UP: put_key(0x0B); break;
					case SDLK_DOWN: put_key(0x0A); break;
					case SDLK_ESCAPE: put_key(0x1B); break;
					case SDLK_TAB: put_key(0x09); break;
					case SDLK_F9: monochrome = !monochrome; break;
					case SDLK_F10: {
						Uint32 fs = SDL_GetWindowFlags(window) & SDL_WINDOW_FULLSCREEN_DESKTOP;
						SDL_SetWindowFullscreen(window, fs ? 0 : SDL_WINDOW_FULLSCREEN_DESKTOP);
						break;
					}
					case SDLK_F11: warp = !warp; break;
					case SDLK_F1: print_help(); break;
					case SDLK_INSERT:
						if (shift && SDL_HasClipboardText()) {
							char *c = SDL_GetClipboardText();
							queue_text(c);
							SDL_free(c);
						}
						break;
					default:
						if (ctrl && key >= SDLK_a && key <= SDLK_z)
							put_key((uint8_t)(key - SDLK_a + 1));
						else if (ctrl && key == SDLK_2)  // ctrl-@
							put_key(0x00);
						break;
					}
					break;
				}

				case SDL_KEYUP: {
					SDL_Keycode key = event.key.keysym.sym;
					SDL_Keymod mod = SDL_GetModState();
					shift = (mod & KMOD_SHIFT) != 0;
					ctrl = (mod & KMOD_CTRL) != 0;
					if (key == SDLK_LALT) button[0] = false;
					else if (key == SDLK_RALT) button[1] = false;
					break;
				}
				}
			}

			if (joystick) {
				for (int a = 0; a < 2 && a < SDL_JoystickNumAxes(joystick); a++)
					paddle[a] = (uint8_t)((SDL_JoystickGetAxis(joystick, a) + 32768) >> 8);
				int nb = SDL_JoystickNumButtons(joystick);
				for (int b = 0; b < 2 && b < nb; b++)
					button[b] = SDL_JoystickGetButton(joystick, b) || button[b];
			}
		}

		// keys typed / pasted: one key each few frames, after the program read the last one
		if (!key_queue.empty() && frame >= type_at && !(lastchar & 0x80)) {
			if (key_queue_delay <= 0) {
				put_key(key_queue.front());
				key_queue.pop_front();
				key_queue_delay = 2;
			}
			else key_queue_delay--;
		}

		int frames_to_run = warp ? 10 : 1;
		for (int f = 0; f < frames_to_run; f++) {
			run_cycles(CYCLES_PER_FRAME);
			if (card_ssc) ssccard.poll((uint64_t)(getclockticks() * 1000.0 / CPU_CLOCK));
			if (warp)
				audio.skip_frame(getclockticks(), card_mockingboard ? &mockingboardcard : NULL);
			else
				audio.end_frame(getclockticks(), card_mockingboard ? &mockingboardcard : NULL, !headless);
			if (audio.peak > max_peak) max_peak = audio.peak;
		}

		frame++;
		blink = frame;

		if (!headless || ((max_frames > 0 && frame >= max_frames) && screenshot)) {
			render_screen(frame);
		}

		if (!headless) {
			SDL_UpdateTexture(texture, NULL, framebuffer, FB_WIDTH * 4);
			SDL_RenderClear(renderer);
			SDL_RenderCopy(renderer, texture, NULL, NULL);
			SDL_RenderPresent(renderer);
			update_title(window);

			// keep 59.92 frames per second
			if (!warp) {
				next_frame_us += frame_us;
				uint64_t now = perf_now_us();
				if (next_frame_us > now) {
					uint64_t wait = next_frame_us - now;
					if (wait > 1000) SDL_Delay((Uint32)(wait / 1000));
				}
				else if (now - next_frame_us > 100000) {
					next_frame_us = now;   // too late (host busy): don't try to catch up
				}
			}
			else {
				next_frame_us = perf_now_us();
			}
		}

		if (trace_frame >= 0 && frame == trace_frame) log_6502 = 1;
		if (max_frames > 0 && frame >= max_frames) done = 1;
	}

	if (dump) {
		dump_text_screen(stdout);
		printf("PC=%04X cycles=%llu z80=%d audio peak=%.3f\n", getPC(), (unsigned long long)getclockticks(), card_z80softcard ? (int)z80card.is_active() : -1, max_peak);
	}
	if (screenshot) save_screenshot(screenshot);

	if (card_diskii) diskiicard.flush_all();
	delete modem;
	audio.close();
	if (joystick) SDL_JoystickClose(joystick);
	if (texture) SDL_DestroyTexture(texture);
	if (renderer) SDL_DestroyRenderer(renderer);
	if (window) SDL_DestroyWindow(window);
	SDL_Quit();

	return 0;
}
