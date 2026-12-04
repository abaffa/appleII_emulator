#pragma once
#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>

// Disk II Interface Card Emulator (16 sector, P5 341-0027 boot ROM)
// by Augusto Baffa dec 2026
//
// Two 5.25" drives (drive 1 and drive 2).
// Supported images: .dsk/.do (DOS 3.3 order), .po (ProDOS order), .nib (raw nibbles)
// Images are converted to nibble tracks (6&2 GCR) when inserted and the
// tracks written by the Apple are decoded back to the image file on eject/exit.
//
// I/O map (n = slot):
//  DEVSEL $C0n0-$C0n7  stepper motor phases 0-3 off/on
//         $C0n8/$C0n9  motor off/on
//         $C0nA/$C0nB  select drive 1/2
//         $C0nC/$C0nD  Q6 L/H
//         $C0nE/$C0nF  Q7 L/H
//  IOSEL  $Cn00-$CnFF  boot ROM (disk2.rom - 256 bytes)

int diskii_slot = 6;
bool card_diskii = true;

#define DISKII_TRACKS        35
#define DISKII_NIB_TRACK     6656
#define DISKII_SECTOR_SIZE   256
#define DISKII_IMAGE_SIZE    (DISKII_TRACKS * 16 * DISKII_SECTOR_SIZE)
#define DISKII_NIB_SIZE      (DISKII_TRACKS * DISKII_NIB_TRACK)

enum DiskImageFormat { DISK_NONE = 0, DISK_DO, DISK_PO, DISK_NIB };

class DiskIICard {

private:

	struct Drive {
		char filename[1024];
		DiskImageFormat format;
		bool loaded;
		bool write_protected;
		bool dirty;
		bool track_dirty[DISKII_TRACKS];
		uint8_t image[DISKII_NIB_SIZE];                         // raw image as in the file
		uint8_t nib[DISKII_TRACKS][DISKII_NIB_TRACK];           // nibblized tracks
		int halftrack;        // head position 0..69
		int phase;            // last stepper phase
		int position;         // byte position inside the track
	};

	Drive drive[2];
	uint8_t rom[256];
	bool rom_loaded = false;

	int  current = 0;          // selected drive (0/1)
	bool motor_on = false;
	uint64_t motor_off_cycle = 0;  // the real drive keeps spinning ~1s after motor off
	bool motor_off_pending = false;
	bool q6 = false, q7 = false;
	uint8_t latch = 0;
	uint8_t phases = 0;
	uint64_t last_nibble_cycle = 0;   // when the current nibble arrived in the data latch

	// 6&2 translation tables
	uint8_t trans62[64];
	uint8_t detrans62[256];

	// physical sector -> logical sector inside the image file
	const int dos_order[16] = { 0x0, 0x7, 0xE, 0x6, 0xD, 0x5, 0xC, 0x4, 0xB, 0x3, 0xA, 0x2, 0x9, 0x1, 0x8, 0xF };
	const int prodos_order[16] = { 0x0, 0x8, 0x1, 0x9, 0x2, 0xA, 0x3, 0xB, 0x4, 0xC, 0x5, 0xD, 0x6, 0xE, 0x7, 0xF };

	void build_tables() {
		static const uint8_t t[64] = {
			0x96, 0x97, 0x9A, 0x9B, 0x9D, 0x9E, 0x9F, 0xA6, 0xA7, 0xAB, 0xAC, 0xAD, 0xAE, 0xAF, 0xB2, 0xB3,
			0xB4, 0xB5, 0xB6, 0xB7, 0xB9, 0xBA, 0xBB, 0xBC, 0xBD, 0xBE, 0xBF, 0xCB, 0xCD, 0xCE, 0xCF, 0xD3,
			0xD6, 0xD7, 0xD9, 0xDA, 0xDB, 0xDC, 0xDD, 0xDE, 0xDF, 0xE5, 0xE6, 0xE7, 0xE9, 0xEA, 0xEB, 0xEC,
			0xED, 0xEE, 0xEF, 0xF2, 0xF3, 0xF4, 0xF5, 0xF6, 0xF7, 0xF9, 0xFA, 0xFB, 0xFC, 0xFD, 0xFE, 0xFF };
		memset(detrans62, 0xFF, sizeof(detrans62));
		for (int i = 0; i < 64; i++) {
			trans62[i] = t[i];
			detrans62[t[i]] = (uint8_t)i;
		}
	}

	const int *sector_order(Drive &d) {
		return (d.format == DISK_PO) ? prodos_order : dos_order;
	}

	static bool ends_with(const char *s, const char *ext) {
		size_t ls = strlen(s), le = strlen(ext);
		if (ls < le) return false;
		for (size_t i = 0; i < le; i++)
			if (tolower((unsigned char)s[ls - le + i]) != tolower((unsigned char)ext[i])) return false;
		return true;
	}

	// ---------------------------------------------------------------- nibblize

	static void put44(uint8_t *&p, uint8_t v) {
		*p++ = (v >> 1) | 0xAA;
		*p++ = v | 0xAA;
	}

	void nibblize_track(Drive &d, int track) {
		uint8_t *p = d.nib[track];
		uint8_t *start = p;
		const int *order = sector_order(d);
		const uint8_t volume = 254;

		for (int i = 0; i < 48; i++) *p++ = 0xFF;   // gap 1

		for (int phys = 0; phys < 16; phys++) {
			// address field
			*p++ = 0xD5; *p++ = 0xAA; *p++ = 0x96;
			put44(p, volume);
			put44(p, (uint8_t)track);
			put44(p, (uint8_t)phys);
			put44(p, (uint8_t)(volume ^ track ^ phys));
			*p++ = 0xDE; *p++ = 0xAA; *p++ = 0xEB;

			for (int i = 0; i < 6; i++) *p++ = 0xFF;  // gap 2

			// data field
			*p++ = 0xD5; *p++ = 0xAA; *p++ = 0xAD;
			const uint8_t *data = &d.image[(track * 16 + order[phys]) * DISKII_SECTOR_SIZE];
			encode62(data, p);
			p += 343;
			*p++ = 0xDE; *p++ = 0xAA; *p++ = 0xEB;

			for (int i = 0; i < 27; i++) *p++ = 0xFF; // gap 3
		}
		while (p < start + DISKII_NIB_TRACK) *p++ = 0xFF;
	}

	void encode62(const uint8_t *data, uint8_t *out) {
		uint8_t buf[342];
		for (int i = 0; i < 86; i++) {
			uint8_t v = 0;
			for (int k = 0; k < 3; k++) {
				int idx = i + k * 86;
				if (idx < 256) {
					uint8_t b = data[idx];
					v |= (uint8_t)((((b & 1) << 1) | ((b & 2) >> 1)) << (k * 2));
				}
			}
			buf[i] = v;
		}
		for (int i = 0; i < 256; i++) buf[86 + i] = data[i] >> 2;

		uint8_t last = 0;
		for (int i = 0; i < 342; i++) {
			out[i] = trans62[(buf[i] ^ last) & 0x3F];
			last = buf[i];
		}
		out[342] = trans62[last & 0x3F];
	}

	bool decode62(const uint8_t *in, uint8_t *data) {
		uint8_t buf[342];
		uint8_t last = 0;
		for (int i = 0; i < 342; i++) {
			uint8_t v = detrans62[in[i]];
			if (v == 0xFF) return false;
			last ^= v;
			buf[i] = last;
		}
		uint8_t chk = detrans62[in[342]];
		if (chk == 0xFF || chk != last) return false;

		for (int i = 0; i < 256; i++) {
			uint8_t aux = (buf[i % 86] >> ((i / 86) * 2)) & 3;
			data[i] = (uint8_t)((buf[86 + i] << 2) | ((aux & 1) << 1) | ((aux & 2) >> 1));
		}
		return true;
	}

	// read the nibble track written by the Apple and update the sectors of the image
	int denibblize_track(Drive &d, int track) {
		const uint8_t *t = d.nib[track];
		const int *order = sector_order(d);
		int found = 0;
		uint8_t tmp[DISKII_NIB_TRACK * 2];
		memcpy(tmp, t, DISKII_NIB_TRACK);
		memcpy(tmp + DISKII_NIB_TRACK, t, DISKII_NIB_TRACK); // wrap around

		for (int i = 0; i < DISKII_NIB_TRACK; i++) {
			if (tmp[i] == 0xD5 && tmp[i + 1] == 0xAA && tmp[i + 2] == 0x96) {
				const uint8_t *a = &tmp[i + 3];
				int trk = ((a[2] << 1) | 1) & a[3];
				int sec = ((a[4] << 1) | 1) & a[5];
				if (sec > 15 || trk != track) continue;

				// look for the data field shortly after the address field
				for (int j = i + 14; j < i + 14 + 64 && j < DISKII_NIB_TRACK * 2 - 346; j++) {
					if (tmp[j] == 0xD5 && tmp[j + 1] == 0xAA && tmp[j + 2] == 0xAD) {
						uint8_t data[256];
						if (decode62(&tmp[j + 3], data)) {
							memcpy(&d.image[(track * 16 + order[sec]) * DISKII_SECTOR_SIZE], data, 256);
							found++;
						}
						break;
					}
				}
			}
		}
		return found;
	}

	// ------------------------------------------------------------------- misc

	DiskImageFormat detect_format(const char *filename, const uint8_t *img, long size) {
		if (size == DISKII_NIB_SIZE || ends_with(filename, ".nib")) return DISK_NIB;
		if (ends_with(filename, ".po")) return DISK_PO;
		if (ends_with(filename, ".do")) return DISK_DO;

		// .dsk can be either: look for a ProDOS volume directory header in block 2
		// (ProDOS order: block 2 = bytes 0x400-0x5FF).
		if (size == DISKII_IMAGE_SIZE) {
			bool dos33 = img[0x11000 + 1] == 0x11 && img[0x11000 + 2] == 0x0F && img[0x11000 + 3] == 0x03; // VTOC
			bool prodos = img[0x400] == 0 && img[0x401] == 0 && (img[0x404] & 0xF0) == 0xF0;
			if (prodos && !dos33) return DISK_PO;
		}
		return DISK_DO;
	}

	void update_motor(uint64_t cycle) {
		if (motor_off_pending && cycle >= motor_off_cycle) {
			motor_on = false;
			motor_off_pending = false;
		}
	}

	// the head is pulled by the magnet that was turned on: half track h sits
	// under phase (h & 3), so the next/previous phase moves it one half track
	void step_head(Drive &d, int phase) {
		int direction = 0;
		int current_phase = d.halftrack & 3;
		if (phase == ((current_phase + 1) & 3)) direction = 1;
		else if (phase == ((current_phase + 3) & 3)) direction = -1;

		if (direction) {
			d.halftrack += direction;
			if (d.halftrack < 0) d.halftrack = 0;
			if (d.halftrack > (DISKII_TRACKS - 1) * 2) d.halftrack = (DISKII_TRACKS - 1) * 2;
		}
		d.phase = phase;
	}

	uint8_t read_nibble(Drive &d) {
		if (!d.loaded) return 0xFF;
		int track = d.halftrack >> 1;
		uint8_t v = d.nib[track][d.position];
		d.position = (d.position + 1) % DISKII_NIB_TRACK;
		return v;
	}

	void write_nibble(Drive &d, uint8_t v) {
		if (!d.loaded || d.write_protected) return;
		int track = d.halftrack >> 1;
		d.nib[track][d.position] = v;
		d.position = (d.position + 1) % DISKII_NIB_TRACK;
		d.track_dirty[track] = true;
		d.dirty = true;
	}

public:

	DiskIICard() {
		build_tables();
		memset(rom, 0, sizeof(rom));
		for (int i = 0; i < 2; i++) {
			drive[i].filename[0] = 0;
			drive[i].format = DISK_NONE;
			drive[i].loaded = false;
			drive[i].write_protected = false;
			drive[i].dirty = false;
			memset(drive[i].track_dirty, 0, sizeof(drive[i].track_dirty));
			drive[i].halftrack = 0;
			drive[i].phase = 0;
			drive[i].position = 0;
		}
	}

	int init(const char *rom_filename) {
		printf("Loading rom: %s\n", rom_filename);
		FILE *f = fopen(rom_filename, "rb");
		if (!f) {
			fprintf(stderr, "Disk II: can't find '%s' (P5 341-0027 boot PROM, 256 bytes). Slot %d will not boot.\n", rom_filename, diskii_slot);
			return -1;
		}
		size_t n = fread(rom, 1, sizeof(rom), f);
		fclose(f);
		rom_loaded = (n == sizeof(rom));
		return rom_loaded ? 0 : -1;
	}

	bool has_rom() { return rom_loaded; }

	// drive_num: 0 = drive 1, 1 = drive 2
	int insert(int drive_num, const char *filename, bool write_protect = false) {
		Drive &d = drive[drive_num & 1];
		eject(drive_num);

		FILE *f = fopen(filename, "rb");
		if (!f) {
			fprintf(stderr, "Disk II: can't open '%s'\n", filename);
			return -1;
		}
		fseek(f, 0, SEEK_END);
		long size = ftell(f);
		fseek(f, 0, SEEK_SET);
		if (size != DISKII_IMAGE_SIZE && size != DISKII_NIB_SIZE) {
			fprintf(stderr, "Disk II: '%s' has an unsupported size (%ld bytes). Expected 143360 (.dsk/.do/.po) or 232960 (.nib)\n", filename, size);
			fclose(f);
			return -1;
		}
		memset(d.image, 0, sizeof(d.image));
		size_t rd = fread(d.image, 1, size, f);
		fclose(f);
		if ((long)rd != size) return -1;

		// check if the file can be written
		f = fopen(filename, "r+b");
		d.write_protected = write_protect || (f == NULL);
		if (f) fclose(f);

		strncpy(d.filename, filename, sizeof(d.filename) - 1);
		d.filename[sizeof(d.filename) - 1] = 0;
		d.format = detect_format(filename, d.image, size);

		if (d.format == DISK_NIB) {
			for (int t = 0; t < DISKII_TRACKS; t++)
				memcpy(d.nib[t], &d.image[t * DISKII_NIB_TRACK], DISKII_NIB_TRACK);
		}
		else {
			for (int t = 0; t < DISKII_TRACKS; t++)
				nibblize_track(d, t);
		}
		d.loaded = true;
		d.dirty = false;
		memset(d.track_dirty, 0, sizeof(d.track_dirty));
		d.position = 0;

		printf("Disk II slot %d drive %d: %s (%s%s)\n", diskii_slot, (drive_num & 1) + 1, filename,
			d.format == DISK_NIB ? "nib" : d.format == DISK_PO ? "ProDOS order" : "DOS order",
			d.write_protected ? ", write protected" : "");
		return 0;
	}

	// write back the changes to the image file
	void flush(int drive_num) {
		Drive &d = drive[drive_num & 1];
		if (!d.loaded || !d.dirty || d.write_protected) return;

		long size;
		if (d.format == DISK_NIB) {
			for (int t = 0; t < DISKII_TRACKS; t++)
				memcpy(&d.image[t * DISKII_NIB_TRACK], d.nib[t], DISKII_NIB_TRACK);
			size = DISKII_NIB_SIZE;
		}
		else {
			for (int t = 0; t < DISKII_TRACKS; t++) {
				if (d.track_dirty[t]) {
					int n = denibblize_track(d, t);
					if (n < 16)
						fprintf(stderr, "Disk II: track %d of '%s': only %d sectors could be decoded\n", t, d.filename, n);
				}
			}
			size = DISKII_IMAGE_SIZE;
		}

		FILE *f = fopen(d.filename, "wb");
		if (!f) {
			fprintf(stderr, "Disk II: can't write '%s'\n", d.filename);
			return;
		}
		fwrite(d.image, 1, size, f);
		fclose(f);
		d.dirty = false;
		memset(d.track_dirty, 0, sizeof(d.track_dirty));
	}

	void eject(int drive_num) {
		Drive &d = drive[drive_num & 1];
		if (d.loaded) flush(drive_num);
		d.loaded = false;
		d.format = DISK_NONE;
		d.filename[0] = 0;
	}

	void flush_all() {
		flush(0);
		flush(1);
	}

	bool is_loaded(int drive_num) { return drive[drive_num & 1].loaded; }
	const char *get_filename(int drive_num) { return drive[drive_num & 1].filename; }
	bool is_motor_on() { return motor_on; }
	int  get_active_drive() { return current; }
	int  get_track(int drive_num) { return drive[drive_num & 1].halftrack >> 1; }

	void reset() {
		motor_on = false;
		motor_off_pending = false;
		q6 = q7 = false;
		phases = 0;
		current = 0;
	}

	// IOSEL ($Cn00-$CnFF)
	uint8_t getRomIoSel(uint16_t addr) {
		return rom[addr & 0xFF];
	}

	// DEVSEL ($C0n0-$C0nF) - same handler for reads and writes
	uint8_t io(uint16_t addr, bool write, uint8_t val, uint64_t cycle) {
		update_motor(cycle);
		Drive &d = drive[current];
		int sw = addr & 0x0F;

		switch (sw) {
		case 0x0: case 0x2: case 0x4: case 0x6:      // phase off
			phases &= ~(1 << (sw >> 1));
			break;
		case 0x1: case 0x3: case 0x5: case 0x7:      // phase on
			phases |= (1 << (sw >> 1));
			if (motor_on) step_head(d, sw >> 1);
			break;
		case 0x8:                                    // motor off (with delay)
			if (motor_on && !motor_off_pending) {
				motor_off_pending = true;
				motor_off_cycle = cycle + 1023000;
			}
			break;
		case 0x9:                                    // motor on
			motor_on = true;
			motor_off_pending = false;
			break;
		case 0xA:                                    // drive 1
			current = 0;
			break;
		case 0xB:                                    // drive 2
			current = 1;
			break;
		case 0xC: q6 = false; break;
		case 0xD: q6 = true;  break;
		case 0xE: q7 = false; break;
		case 0xF: q7 = true;  break;
		}

		Drive &dd = drive[current];

		if (write && q7 && q6) {
			// load the data latch with the byte to be written
			latch = val;
		}

		if (sw == 0xC) {
			if (motor_on) {
				if (q7) {
					// write mode: shift the latch to the disk
					write_nibble(dd, latch);
				}
				else if (!write) {
					// read mode: a new nibble arrives every 32 cycles (4us/bit). Reading again
					// before that returns the latch still shifting (bit 7 clear), like the real
					// card: RWTS uses this to see that the disk is spinning and it also stops
					// the same nibble from being read twice.
					if (cycle - last_nibble_cycle >= 32 || cycle < last_nibble_cycle) {
						latch = read_nibble(dd);
						last_nibble_cycle = cycle;
					}
					else {
						latch &= 0x7F;
					}
				}
			}
			else {
				latch = 0x00;
			}
		}
		else if (sw == 0xE && q6 && !q7) {
			// sense write protect
			latch = (dd.loaded && dd.write_protected) ? 0x80 : 0x00;
		}
		else if (sw == 0xD && !q7) {
			latch = (dd.loaded && dd.write_protected) ? 0x80 : 0x00;
		}

		// only even addresses return the data latch; odd ones return the floating bus
		if (!(addr & 1)) return latch;
		return 0xFF;
	}
};
