#pragma once
#include <stdio.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <vector>

// Sweet Micro Systems Mockingboard (Sound II / "C") Emulator
// by Augusto Baffa dec 2026
//
// Two 6522 VIAs, each one driving a General Instrument AY-3-8910 sound chip.
//   VIA 1 at $Cn00-$Cn0F -> AY #1 (left channel)
//   VIA 2 at $Cn80-$Cn8F -> AY #2 (right channel)
// VIA port A = AY data bus, port B bits: 0 = BC1, 1 = BDIR, 2 = /RESET
// The VIA timers generate IRQs (used by most music players).
//
// Default slot is 5. With the -mb4 parameter the card goes to slot 4 and the
// Z80 SoftCard is removed (most games look for the Mockingboard in slot 4).

int mockingboard_slot = 5;
bool card_mockingboard = true;

#define MB_CLOCK 1020484.0   // AY clock = Apple II CPU clock

// ---------------------------------------------------------------------------
// AY-3-8910
// ---------------------------------------------------------------------------
class AY8910 {
public:
	uint8_t reg[16];

private:
	double tone_cnt[3];
	int tone_out[3];
	double noise_cnt;
	uint32_t lfsr;
	int noise_out;
	double env_cnt;
	int env_step;          // 0..15 inside the current envelope cycle
	bool env_holding;
	bool env_attack;       // current direction (true = rising)
	int env_vol;

	double step8;          // AY clock / 8 ticks per output sample  (tone counters)
	double step16;         // AY clock / 16 ticks per output sample (noise / envelope)

	int tone_period(int ch) {
		int p = reg[ch * 2] | ((reg[ch * 2 + 1] & 0x0F) << 8);
		return p ? p : 1;
	}

	void env_restart() {
		env_step = 0;
		env_cnt = 0;
		env_holding = false;
		env_attack = (reg[13] & 0x04) != 0;
		env_vol = env_attack ? 0 : 15;
	}

	void env_tick() {
		if (env_holding) return;
		env_step++;
		if (env_step > 15) {
			uint8_t shape = reg[13] & 0x0F;
			env_step = 0;
			if (!(shape & 0x08)) {                 // CONT = 0: one cycle, then 0
				env_holding = true;
				env_vol = 0;
				return;
			}
			if (shape & 0x01) {                    // HOLD
				env_holding = true;
				bool att = (shape & 0x04) != 0;
				bool alt = (shape & 0x02) != 0;
				env_vol = (att ^ alt) ? 15 : 0;
				return;
			}
			if (shape & 0x02) env_attack = !env_attack; // ALTERNATE
		}
		env_vol = env_attack ? env_step : 15 - env_step;
	}

public:
	AY8910() { reset(); set_rate(44100); }

	void set_rate(int sample_rate) {
		step8 = MB_CLOCK / 8.0 / sample_rate;
		step16 = MB_CLOCK / 16.0 / sample_rate;
	}

	void reset() {
		memset(reg, 0, sizeof(reg));
		reg[7] = 0xFF;
		for (int i = 0; i < 3; i++) { tone_cnt[i] = 0; tone_out[i] = 0; }
		noise_cnt = 0;
		lfsr = 1;
		noise_out = 0;
		env_step = 0;
		env_holding = true;
		env_attack = false;
		env_vol = 0;
		env_cnt = 0;
	}

	void write(int r, uint8_t v) {
		r &= 0x0F;
		static const uint8_t mask[16] = { 0xFF,0x0F,0xFF,0x0F,0xFF,0x0F,0x1F,0xFF,0x1F,0x1F,0x1F,0xFF,0xFF,0x0F,0xFF,0xFF };
		reg[r] = v & mask[r];
		if (r == 13) env_restart();
	}

	uint8_t read(int r) { return reg[r & 0x0F]; }

	// one output sample (0.0 .. ~1.0)
	float sample() {
		static const float vol_table[16] = {
			0.0f, 0.0137f, 0.0205f, 0.0291f, 0.0423f, 0.0618f, 0.0847f, 0.1369f,
			0.1691f, 0.2647f, 0.3527f, 0.4499f, 0.5704f, 0.6873f, 0.8482f, 1.0f };

		for (int ch = 0; ch < 3; ch++) {
			int p = tone_period(ch);
			tone_cnt[ch] += step8;
			if (tone_cnt[ch] >= p) {
				int n = (int)(tone_cnt[ch] / p);
				tone_cnt[ch] -= n * p;
				if (n & 1) tone_out[ch] ^= 1;
			}
		}

		int np = reg[6] & 0x1F; if (!np) np = 1;
		noise_cnt += step16;
		while (noise_cnt >= np) {
			noise_cnt -= np;
			// 17 bit LFSR, taps 0 and 3
			uint32_t bit = (lfsr ^ (lfsr >> 3)) & 1;
			lfsr = (lfsr >> 1) | (bit << 16);
			noise_out = lfsr & 1;
		}

		int ep = reg[11] | (reg[12] << 8); if (!ep) ep = 1;
		if (!env_holding) {
			env_cnt += step16;
			while (env_cnt >= ep) {
				env_cnt -= ep;
				env_tick();
			}
		}

		float out = 0;
		uint8_t mix = reg[7];
		for (int ch = 0; ch < 3; ch++) {
			int t = tone_out[ch] | ((mix >> ch) & 1);
			int n = noise_out | ((mix >> (ch + 3)) & 1);
			if (t & n) {
				int v = reg[8 + ch];
				int lvl = (v & 0x10) ? env_vol : (v & 0x0F);
				out += vol_table[lvl];
			}
		}
		return out / 3.0f;
	}
};

// ---------------------------------------------------------------------------
// 6522 VIA (only what the Mockingboard uses: ports, timers, IRQ)
// ---------------------------------------------------------------------------
class VIA6522 {
public:
	uint8_t orb = 0, ora = 0, ddrb = 0, ddra = 0;
	uint8_t acr = 0, pcr = 0, ifr = 0, ier = 0, sr = 0;
	uint16_t t1_latch = 0xFFFF;
	int32_t t1_counter = 0xFFFF;
	bool t1_armed = false;
	uint8_t t2_latch_lo = 0xFF;
	int32_t t2_counter = 0xFFFF;
	bool t2_armed = false;
	uint8_t ira = 0xFF;            // value presented on port A pins (AY read)
	uint64_t last_cycle = 0;

	void reset() {
		orb = ora = ddrb = ddra = 0;
		acr = pcr = ifr = ier = sr = 0;
		t1_armed = t2_armed = false;
		t1_counter = 0xFFFF;
		t2_counter = 0xFFFF;
	}

	bool irq() { return (ifr & ier & 0x7F) != 0; }

	// advance the timers to the given cycle
	void update(uint64_t cycle) {
		if (cycle <= last_cycle) { last_cycle = cycle; return; }
		int64_t delta = (int64_t)(cycle - last_cycle);
		last_cycle = cycle;

		// Timer 1
		int64_t c1 = (int64_t)t1_counter - delta;
		if (c1 < 0) {
			if (acr & 0x40) {
				// free running: reload with latch (period = N + 2)
				int64_t period = (int64_t)t1_latch + 2;
				ifr |= 0x40;
				c1 = period + (c1 % period);
				if (c1 >= period) c1 -= period;
			}
			else {
				if (t1_armed) {
					ifr |= 0x40;
					t1_armed = false;
				}
				c1 = 0x10000 + (c1 % 0x10000);
				if (c1 >= 0x10000) c1 -= 0x10000;
			}
		}
		t1_counter = (int32_t)c1;

		// Timer 2 (one shot, counting phi2)
		if (!(acr & 0x20)) {
			int64_t c2 = (int64_t)t2_counter - delta;
			if (c2 < 0) {
				if (t2_armed) {
					ifr |= 0x20;
					t2_armed = false;
				}
				c2 = 0x10000 + (c2 % 0x10000);
				if (c2 >= 0x10000) c2 -= 0x10000;
			}
			t2_counter = (int32_t)c2;
		}
	}

	uint8_t read(int r, uint64_t cycle) {
		update(cycle);
		switch (r & 0x0F) {
		case 0x0: return (orb & ddrb) | (0xFF & ~ddrb);
		case 0x1: case 0xF: return (ora & ddra) | (ira & ~ddra);
		case 0x2: return ddrb;
		case 0x3: return ddra;
		case 0x4: ifr &= ~0x40; return (uint8_t)(t1_counter & 0xFF);
		case 0x5: return (uint8_t)((t1_counter >> 8) & 0xFF);
		case 0x6: return (uint8_t)(t1_latch & 0xFF);
		case 0x7: return (uint8_t)(t1_latch >> 8);
		case 0x8: ifr &= ~0x20; return (uint8_t)(t2_counter & 0xFF);
		case 0x9: return (uint8_t)((t2_counter >> 8) & 0xFF);
		case 0xA: return sr;
		case 0xB: return acr;
		case 0xC: return pcr;
		case 0xD: return (uint8_t)((ifr & 0x7F) | (irq() ? 0x80 : 0));
		case 0xE: return ier | 0x80;
		}
		return 0;
	}

	// returns true when port B was written (AY control lines changed)
	bool write(int r, uint8_t v, uint64_t cycle) {
		update(cycle);
		switch (r & 0x0F) {
		case 0x0: orb = v; return true;
		case 0x1: case 0xF: ora = v; break;
		case 0x2: ddrb = v; return true;
		case 0x3: ddra = v; break;
		case 0x4: case 0x6: t1_latch = (t1_latch & 0xFF00) | v; break;
		case 0x5:
			t1_latch = (t1_latch & 0x00FF) | (v << 8);
			t1_counter = t1_latch + 1;
			ifr &= ~0x40;
			t1_armed = true;
			break;
		case 0x7:
			t1_latch = (t1_latch & 0x00FF) | (v << 8);
			ifr &= ~0x40;
			break;
		case 0x8: t2_latch_lo = v; break;
		case 0x9:
			t2_counter = (v << 8) | t2_latch_lo;
			t2_counter += 1;
			ifr &= ~0x20;
			t2_armed = true;
			break;
		case 0xA: sr = v; break;
		case 0xB: acr = v; break;
		case 0xC: pcr = v; break;
		case 0xD: ifr &= ~(v & 0x7F); break;
		case 0xE:
			if (v & 0x80) ier |= (v & 0x7F);
			else ier &= ~(v & 0x7F);
			break;
		}
		return false;
	}

	uint8_t port_b() { return (orb & ddrb) | (0xFF & ~ddrb); }
	uint8_t port_a() { return (ora & ddra) | (0xFF & ~ddra); }
};

// ---------------------------------------------------------------------------
// Mockingboard
// ---------------------------------------------------------------------------
class MockingboardCard {

private:
	struct AYEvent {
		uint64_t cycle;
		uint8_t chip, reg, val;
	};

	VIA6522 via[2];
	AY8910 ay[2];
	uint8_t ay_latch[2] = { 0, 0 };
	std::vector<AYEvent> events;   // register writes of the current audio frame

	void ay_bus(int n, uint64_t cycle) {
		uint8_t b = via[n].port_b();
		if (!(b & 0x04)) {                 // /RESET low
			AYEvent e = { cycle, (uint8_t)n, 0xFF, 0 };
			events.push_back(e);
			ay_latch[n] = 0;
			return;
		}
		switch (b & 0x03) {
		case 0x03:                         // latch address
			ay_latch[n] = via[n].port_a() & 0x0F;
			break;
		case 0x02: {                       // write
			AYEvent e = { cycle, (uint8_t)n, ay_latch[n], via[n].port_a() };
			events.push_back(e);
			// keep a shadow copy for reads
			shadow[n][ay_latch[n]] = via[n].port_a();
			break;
		}
		case 0x01:                         // read
			via[n].ira = shadow[n][ay_latch[n]];
			break;
		default:                           // inactive
			break;
		}
	}

	uint8_t shadow[2][16];

public:
	MockingboardCard() {
		memset(shadow, 0, sizeof(shadow));
	}

	void reset(uint64_t cycle) {
		for (int i = 0; i < 2; i++) {
			via[i].reset();
			via[i].last_cycle = cycle;
			AYEvent e = { cycle, (uint8_t)i, 0xFF, 0 };
			events.push_back(e);
		}
	}

	void set_rate(int rate) {
		ay[0].set_rate(rate);
		ay[1].set_rate(rate);
	}

	bool irq_pending(uint64_t cycle) {
		via[0].update(cycle);
		via[1].update(cycle);
		return via[0].irq() || via[1].irq();
	}

	// IOSEL ($Cn00-$CnFF)
	uint8_t read(uint16_t addr, uint64_t cycle) {
		int n = (addr & 0x80) ? 1 : 0;
		return via[n].read(addr & 0x0F, cycle);
	}

	void write(uint16_t addr, uint8_t val, uint64_t cycle) {
		int n = (addr & 0x80) ? 1 : 0;
		bool portb = via[n].write(addr & 0x0F, val, cycle);
		if (portb) ay_bus(n, cycle);
	}

	// Render one audio frame. left/right receive 'count' samples covering the
	// cycles [start_cycle, start_cycle + count * cycles_per_sample).
	void render(float *left, float *right, int count, uint64_t start_cycle, double cycles_per_sample) {
		size_t ev = 0;
		for (int i = 0; i < count; i++) {
			uint64_t c = start_cycle + (uint64_t)(i * cycles_per_sample);
			while (ev < events.size() && events[ev].cycle <= c) {
				AYEvent &e = events[ev++];
				if (e.reg == 0xFF) ay[e.chip].reset();
				else ay[e.chip].write(e.reg, e.val);
			}
			left[i] = ay[0].sample();
			right[i] = ay[1].sample();
		}
		while (ev < events.size()) {
			AYEvent &e = events[ev++];
			if (e.reg == 0xFF) ay[e.chip].reset();
			else ay[e.chip].write(e.reg, e.val);
		}
		events.clear();
	}

	// discard events when no audio is being produced
	void drop_events() {
		for (size_t i = 0; i < events.size(); i++) {
			AYEvent &e = events[i];
			if (e.reg == 0xFF) ay[e.chip].reset();
			else ay[e.chip].write(e.reg, e.val);
		}
		events.clear();
	}

	bool is_active() {
		// any tone/noise channel with volume
		for (int c = 0; c < 2; c++)
			for (int ch = 0; ch < 3; ch++)
				if (ay[c].reg[8 + ch] & 0x1F) return true;
		return false;
	}
};
