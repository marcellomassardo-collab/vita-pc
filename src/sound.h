// The Vita's sound: a USB microphone played on the PC's speakers.
#pragma once
#include <SDL3/SDL_audio.h>
#include <atomic>
#include <functional>
#include <mutex>
#include <vector>

class Sound {
public:
	static const int RATE = 48000; // stereo, 16 bit
	~Sound() { close(); }
	bool open(); // false without a Vita microphone; harmless when already open
	void close();
	void volume(int v); // 0-100; 0 also stops the playback
	void tap(std::function<void(const int16_t *, size_t)> f); // a copy for recordings (n = samples of both channels)
private:
	static void SDLCALL heard(void *me, SDL_AudioStream *s, int more, int total);
	SDL_AudioStream *in = nullptr, *out = nullptr;
	std::atomic<int> vol{0};
	std::mutex mx;
	std::recursive_mutex gate; // the devices: opened by the window and by a recording
	std::function<void(const int16_t *, size_t)> copy;
	std::vector<int16_t> buf;
	float depth = 0;
	int dry = 0;
};
