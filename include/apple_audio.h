#pragma once
#include <stdio.h>
#include <stdint.h>
#include <string.h>
#include <math.h>
#include <vector>
#include "SDL2/SDL.h"
#include "card_mockingboard.h"

// Apple II audio: 1-bit speaker ($C030) + Mockingboard, mixed in stereo.
// by Augusto Baffa dec 2026
//
// The CPU runs a whole video frame and then the audio for the same cycles is
// generated: speaker toggles are time stamped with the CPU cycle counter and the
// Mockingboard keeps a list of AY register writes (also time stamped).

#define AUDIO_SAMPLE_RATE 44100
#define AUDIO_MAX_FRAME   8192

class AppleAudio {

private:
	SDL_AudioDeviceID dev = 0;
	bool enabled = false;

	std::vector<uint64_t> toggles;
	float spk_level = 0.5f;
	float hp_in = 0, hp_out = 0;      // DC blocker (the real speaker can't hold a DC level)
	float mbl_in = 0, mbl_out = 0, mbr_in = 0, mbr_out = 0;
	uint64_t frame_start = 0;
	double frac = 0;

	float spk[AUDIO_MAX_FRAME];
	float mbl[AUDIO_MAX_FRAME];
	float mbr[AUDIO_MAX_FRAME];
	int16_t out[AUDIO_MAX_FRAME * 2];

public:
	double cpu_clock = 1020484.0;
	float peak = 0;                   // last frame peak (debug / tests)
	int volume = 100;                 // 0..100
	FILE *wav = NULL;                 // optional recording (-wav)
	uint32_t wav_samples = 0;

	void wav_open(const char *filename) {
		wav = fopen(filename, "wb");
		if (!wav) return;
		uint8_t hdr[44] = { 0 };
		fwrite(hdr, 1, 44, wav);
		wav_samples = 0;
	}

	void wav_close() {
		if (!wav) return;
		uint32_t data = wav_samples * 4;
		uint8_t h[44];
		memcpy(h, "RIFF", 4); uint32_t v = 36 + data; memcpy(h + 4, &v, 4);
		memcpy(h + 8, "WAVEfmt ", 8); v = 16; memcpy(h + 16, &v, 4);
		uint16_t w = 1; memcpy(h + 20, &w, 2); w = 2; memcpy(h + 22, &w, 2);
		v = AUDIO_SAMPLE_RATE; memcpy(h + 24, &v, 4); v = AUDIO_SAMPLE_RATE * 4; memcpy(h + 28, &v, 4);
		w = 4; memcpy(h + 32, &w, 2); w = 16; memcpy(h + 34, &w, 2);
		memcpy(h + 36, "data", 4); memcpy(h + 40, &data, 4);
		fseek(wav, 0, SEEK_SET);
		fwrite(h, 1, 44, wav);
		fclose(wav);
		wav = NULL;
	}

	int init(bool open_device) {
		if (!open_device) return 0;
		if (SDL_InitSubSystem(SDL_INIT_AUDIO) != 0) {
			fprintf(stderr, "Audio: %s\n", SDL_GetError());
			return -1;
		}
		SDL_AudioSpec want, have;
		SDL_zero(want);
		want.freq = AUDIO_SAMPLE_RATE;
		want.format = AUDIO_S16SYS;
		want.channels = 2;
		want.samples = 1024;
		want.callback = NULL;
		dev = SDL_OpenAudioDevice(NULL, 0, &want, &have, 0);
		if (!dev) {
			fprintf(stderr, "Audio: %s\n", SDL_GetError());
			return -1;
		}
		enabled = true;
		SDL_PauseAudioDevice(dev, 0);
		return 0;
	}

	void close() {
		wav_close();
		if (dev) SDL_CloseAudioDevice(dev);
		dev = 0;
		enabled = false;
	}

	void begin(uint64_t cycle) {
		frame_start = cycle;
		toggles.clear();
	}

	void speaker_toggle(uint64_t cycle) {
		toggles.push_back(cycle);
	}

	// queued audio in milliseconds
	int queued_ms() {
		if (!enabled) return 0;
		return (int)(SDL_GetQueuedAudioSize(dev) / 4 * 1000 / AUDIO_SAMPLE_RATE);
	}

	// generate the audio of the cycles [frame_start, end_cycle)
	void end_frame(uint64_t end_cycle, MockingboardCard *mb, bool queue) {
		double cps = cpu_clock / AUDIO_SAMPLE_RATE;
		double exact = (double)(end_cycle - frame_start) / cps + frac;
		int n = (int)exact;
		frac = exact - n;
		if (n > AUDIO_MAX_FRAME) n = AUDIO_MAX_FRAME;

		// speaker
		size_t t = 0;
		for (int i = 0; i < n; i++) {
			uint64_t c = frame_start + (uint64_t)((i + 1) * cps);
			// average the level inside the sample period (simple band limiting)
			while (t < toggles.size() && toggles[t] < c) {
				spk_level = -spk_level;
				t++;
			}
			float x = spk_level;
			float y = x - hp_in + 0.995f * hp_out;
			hp_in = x;
			hp_out = y;
			spk[i] = y;
		}
		toggles.clear();

		// mockingboard
		if (mb) {
			mb->render(mbl, mbr, n, frame_start, cps);
		}
		else {
			memset(mbl, 0, sizeof(float) * n);
			memset(mbr, 0, sizeof(float) * n);
		}

		for (int i = 0; i < n; i++) {
			float yl = mbl[i] - mbl_in + 0.998f * mbl_out;
			mbl_in = mbl[i]; mbl_out = yl; mbl[i] = yl;
			float yr = mbr[i] - mbr_in + 0.998f * mbr_out;
			mbr_in = mbr[i]; mbr_out = yr; mbr[i] = yr;
		}

		float vol = volume / 100.0f;
		float pk = 0;
		for (int i = 0; i < n; i++) {
			float l = (spk[i] * 0.45f + mbl[i] * 0.55f) * vol;
			float r = (spk[i] * 0.45f + mbr[i] * 0.55f) * vol;
			if (l > 1) l = 1;
			if (l < -1) l = -1;
			if (r > 1) r = 1;
			if (r < -1) r = -1;
			if (fabsf(l) > pk) pk = fabsf(l);
			if (fabsf(r) > pk) pk = fabsf(r);
			out[i * 2] = (int16_t)(l * 32000);
			out[i * 2 + 1] = (int16_t)(r * 32000);
		}
		peak = pk;
		if (wav) {
			fwrite(out, 4, n, wav);
			wav_samples += n;
		}

		if (enabled && queue) {
			// keep the latency bounded (~150 ms)
			if (queued_ms() < 150)
				SDL_QueueAudio(dev, out, n * 4);
		}
		frame_start = end_cycle;
	}

	// drop pending events (warp mode)
	void skip_frame(uint64_t end_cycle, MockingboardCard *mb) {
		toggles.clear();
		if (mb) mb->drop_events();
		frame_start = end_cycle;
		frac = 0;
	}
};
