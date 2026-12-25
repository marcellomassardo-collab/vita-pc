#include "sound.h"
#include <SDL3/SDL.h>
#include <algorithm>

static const int AHEAD = 25; // ms of sound kept ready to play

void SDLCALL Sound::heard(void *p, SDL_AudioStream *s, int, int)
{
	Sound &m = *(Sound *)p;
	int n = SDL_GetAudioStreamAvailable(s);
	if (n <= 0) return;
	m.buf.resize(n / 2);
	n = SDL_GetAudioStreamData(s, m.buf.data(), n);
	if (n <= 0) return;
	{ std::lock_guard<std::mutex> l(m.mx); if (m.copy) m.copy(m.buf.data(), n / 2); }
	if (!m.out || !m.vol) return;
	const int MS = RATE / 1000 * 4;
	int q = SDL_GetAudioStreamQueued(m.out) / MS;
	if (q > 8 * AHEAD) { SDL_ClearAudioStream(m.out); q = 0; } // (the PC was asleep or busy)
	if (!q) { // starting, or it ran dry
		m.dry++;
		std::vector<int16_t> quiet((size_t)RATE / 1000 * 2 * AHEAD, 0);
		SDL_PutAudioStreamData(m.out, quiet.data(), (int)quiet.size() * 2);
		q = (int)m.depth ? (int)m.depth : AHEAD;
	}
	// The Vita's clock and the PC's are never quite the same: the speed follows the depth, far too little to be heard.
	m.depth += (q - m.depth) * .02f;
	SDL_SetAudioStreamFrequencyRatio(m.out, 1 + std::clamp((m.depth - AHEAD) / AHEAD * .004f, -.004f, .004f));
	SDL_PutAudioStreamData(m.out, m.buf.data(), n);
}

bool Sound::open()
{
	std::lock_guard<std::recursive_mutex> g(gate);
	if (in) return true;
	int n = 0;
	SDL_AudioDeviceID *d = SDL_GetAudioRecordingDevices(&n), id = 0;
	for (int i = 0; i < n && !id; i++) { const char *s = SDL_GetAudioDeviceName(d[i]); if (s && SDL_strcasestr(s, "vitastream")) id = d[i]; }
	SDL_free(d);
	if (!id) return false;
	SDL_AudioSpec spec = {SDL_AUDIO_S16, 2, RATE};
	out = SDL_OpenAudioDeviceStream(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK, &spec, nullptr, nullptr);
	if (out) { SDL_SetAudioStreamGain(out, vol / 100.f); SDL_ResumeAudioStreamDevice(out); }
	depth = AHEAD;
	dry = 0;
	in = SDL_OpenAudioDeviceStream(id, &spec, heard, this);
	if (!in) { SDL_Log("sound: %s", SDL_GetError()); close(); return false; }
	SDL_ResumeAudioStreamDevice(in);
	return true;
}

void Sound::close()
{
	std::lock_guard<std::recursive_mutex> g(gate);
	if (in) SDL_Log("sound: %.0f ms ahead, started %d times", depth, dry);
	if (in) SDL_DestroyAudioStream(in); // (waits for the callback)
	if (out) SDL_DestroyAudioStream(out);
	in = out = nullptr;
}

void Sound::volume(int v)
{
	std::lock_guard<std::recursive_mutex> g(gate);
	vol = std::clamp(v, 0, 100);
	if (!out) return;
	SDL_SetAudioStreamGain(out, vol / 100.f);
	if (!vol) SDL_ClearAudioStream(out);
}

void Sound::tap(std::function<void(const int16_t *, size_t)> f) { std::lock_guard<std::mutex> l(mx); copy = std::move(f); }
