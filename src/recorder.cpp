#include "recorder.h"
#include "text.h"
#include <SDL3/SDL.h>
#include <filesystem>
#include <fstream>

namespace fs = std::filesystem;
using Args = std::vector<std::string>;

static SDL_Process *launch(const Args &a, bool input)
{
	std::vector<const char *> v;
	for (auto &s : a) v.push_back(s.c_str());
	v.push_back(nullptr);
	SDL_PropertiesID p = SDL_CreateProperties();
	SDL_SetPointerProperty(p, SDL_PROP_PROCESS_CREATE_ARGS_POINTER, (void *)v.data());
	SDL_SetNumberProperty(p, SDL_PROP_PROCESS_CREATE_STDIN_NUMBER, input ? SDL_PROCESS_STDIO_APP : SDL_PROCESS_STDIO_NULL);
	SDL_SetNumberProperty(p, SDL_PROP_PROCESS_CREATE_STDOUT_NUMBER, SDL_PROCESS_STDIO_NULL);
	SDL_SetNumberProperty(p, SDL_PROP_PROCESS_CREATE_STDERR_NUMBER, SDL_PROCESS_STDIO_NULL);
	SDL_Process *r = SDL_CreateProcessWithProperties(p);
	SDL_DestroyProperties(p);
	return r;
}

static bool finish(SDL_Process *p)
{
	int code = -1;
	bool done = p && SDL_WaitProcess(p, true, &code);
	if (p) SDL_DestroyProcess(p);
	return done && !code;
}

static const std::string &ffmpeg()
{
	static std::string found;
	if (!found.empty()) return found;
	const char *b = SDL_GetBasePath();
	for (std::string s : {b ? std::string(b) + "ffmpeg" : std::string("ffmpeg"), std::string("ffmpeg"), std::string("/opt/homebrew/bin/ffmpeg"), std::string("/usr/local/bin/ffmpeg")}) // (a Mac program started from the Finder does not see the PATH)
		if (finish(launch({s, "-version"}, false))) { found = s; break; }
	return found;
}

static const Args &encoder() // the graphics card's when it has one
{
	static Args best;
	if (!best.empty()) return best;
	static const Args all[] = {
#ifdef __APPLE__
		{"h264_videotoolbox", "-b:v", "20M"},
#else
		{"h264_nvenc", "-preset", "p4", "-cq", "20"},
#endif
		{"libx264", "-preset", "veryfast", "-crf", "20"},
#ifdef _WIN32
		{"h264_mf", "-b:v", "20M"},
#endif
	};
	for (auto &e : all) {
		Args a = {ffmpeg(), "-loglevel", "error", "-f", "lavfi", "-i", "color=s=640x480:r=60:d=0.1", "-pix_fmt", "yuv420p", "-c:v"};
		a.insert(a.end(), e.begin(), e.end());
		for (auto s : {"-f", "null", "-"}) a.push_back(s);
		if (finish(launch(a, false))) { best = e; break; }
	}
	SDL_Log("recording with %s", best.empty() ? "nothing" : best[0].c_str());
	return best;
}

static void wav_header(std::ofstream &f, uint32_t bytes)
{
	struct { char riff[4]; uint32_t size; char wave[8]; uint32_t n; uint16_t pcm, ch; uint32_t rate, second; uint16_t align, bits; char data[4]; uint32_t bytes; } h =
		{{'R', 'I', 'F', 'F'}, 36 + bytes, {'W', 'A', 'V', 'E', 'f', 'm', 't', ' '}, 16, 1, 2, Sound::RATE, Sound::RATE * 4, 4, 16, {'d', 'a', 't', 'a'}, bytes};
	static_assert(sizeof h == 44, "WAV header");
	f.seekp(0);
	f.write((const char *)&h, sizeof h);
}

void Recorder::start(Frames &f, Sound &s, const std::string &file, std::function<void(std::string)> say)
{
	if (working) return;
	if (t.joinable()) t.join();
	on = working = true;
	t = std::thread([this, &f, &s, file, say] {
		if (ffmpeg().empty()) say(tr("Recording needs ffmpeg: install it and try again"));
		else {
			say(tr("Recording"));
			bool good = run(f, s, file);
			char b[600];
			SDL_snprintf(b, sizeof b, tr("Recording saved: %s"), fs::u8path(file).filename().u8string().c_str());
			say(good ? b : tr("The recording did not work"));
		}
		on = working = false;
	});
}

bool Recorder::run(Frames &f, Sound &s, const std::string &file)
{
	const Args &e = encoder();
	if (e.empty()) return false;
	const std::string video = file + ".video.mp4", audio = file + ".wav";
	Args a = {ffmpeg(), "-y", "-loglevel", "error", "-thread_queue_size", "64", "-use_wallclock_as_timestamps", "1", "-f", "rawvideo", "-pix_fmt", "nv12",
		"-video_size", std::to_string(f.W) + "x" + std::to_string(f.H), "-framerate", "60", "-i", "-", "-fps_mode", "cfr", "-r", "60",
		"-vf", "scale=in_range=full:in_color_matrix=bt601:out_range=tv:out_color_matrix=bt709,format=yuv420p", "-colorspace", "bt709", "-color_primaries", "bt709", "-color_trc", "bt709", "-color_range", "tv", "-c:v"};
	a.insert(a.end(), e.begin(), e.end());
	a.push_back(video);
	SDL_Process *p = launch(a, true);
	if (!p) return false;
	SDL_IOStream *in = SDL_GetProcessInput(p);

	std::ofstream wav;
	std::atomic<bool> rolling{false};
	uint32_t bytes = 0;
	std::atomic<uint64_t> t0{0};
	bool sound = s.open();
	if (sound) {
		wav.open(fs::u8path(audio), std::ios::binary);
		wav_header(wav, 0);
		s.tap([&](const int16_t *q, size_t n) {
			if (!rolling) return;
			// the sound can stop for a while (the Vita restarts): silence in its place, or what follows would come too early
			const uint64_t due = (SDL_GetTicksNS() - t0) / 1000 * Sound::RATE / 1000000 * 4, have = bytes + (uint64_t)n * 2;
			if (due > have + Sound::RATE) { // (a quarter of a second)
				const std::vector<char> quiet((size_t)(due - have), 0);
				wav.write(quiet.data(), quiet.size());
				bytes += (uint32_t)quiet.size();
			}
			wav.write((const char *)q, n * 2);
			bytes += (uint32_t)n * 2;
		});
	}
	std::vector<uint8_t> b;
	uint64_t seen = f.count;
	bool good = true;
	int n = 0;
	while (on && good) {
		if (!f.copy(seen, b, 500)) continue;
		if (!rolling) t0 = SDL_GetTicksNS();
		rolling = true; // (the sound starts with the first picture)
		for (size_t k = 0; k < b.size();) {
			size_t g = SDL_WriteIO(in, b.data() + k, b.size() - k);
			k += g;
			if (!g) { if (SDL_GetIOStatus(in) != SDL_IO_STATUS_NOT_READY) { good = false; break; } SDL_Delay(1); }
		}
		n++;
	}
	if (sound) { s.tap(nullptr); wav_header(wav, bytes); wav.close(); }
	SDL_CloseIO(in);
	good = finish(p) && good && n;
	std::error_code x;
	if (good && bytes) good = finish(launch({ffmpeg(), "-y", "-loglevel", "error", "-i", video, "-i", audio, "-c:v", "copy", "-c:a", "aac", "-b:a", "192k", "-movflags", "+faststart", file}, false));
	else if (good) fs::rename(fs::u8path(video), fs::u8path(file), x);
	if (good) fs::remove(fs::u8path(video), x); // (kept if the last step failed)
	fs::remove(fs::u8path(audio), x);
	return good && !x;
}
