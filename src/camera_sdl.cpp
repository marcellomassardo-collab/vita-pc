// The Vita's camera through SDL (macOS; on other systems only to try this path).
#include "camera.h"
#include <SDL3/SDL.h>
#include <atomic>
#include <thread>

static SDL_CameraID vita_camera()
{
	int n = 0;
	SDL_CameraID *c = SDL_GetCameras(&n), id = 0;
	for (int i = 0; i < n && !id; i++) { const char *s = SDL_GetCameraName(c[i]); if (s && SDL_strcasestr(s, "vitastream")) id = c[i]; }
	SDL_free(c);
	return id;
}

struct SdlCamera : Camera {
	Frames &f;
	SDL_Camera *c = nullptr;
	std::atomic<bool> on{true};
	std::thread t;
	explicit SdlCamera(Frames &x) : f(x) {}
	~SdlCamera() { on = false; if (t.joinable()) t.join(); if (c) SDL_CloseCamera(c); }
	bool start()
	{
		SDL_CameraID id = vita_camera();
		if (!id) return false;
		int n = 0;
		SDL_CameraSpec **s = SDL_GetCameraSupportedFormats(id, &n), want = {};
		for (int i = 0; s && i < n; i++) {
			SDL_Log("camera offers %s %dx%d %d/%d", SDL_GetPixelFormatName(s[i]->format), s[i]->width, s[i]->height, s[i]->framerate_numerator, s[i]->framerate_denominator);
			if (!want.width && s[i]->format == SDL_PIXELFORMAT_NV12 && s[i]->width == f.W && s[i]->height == f.H) want = *s[i];
		}
		SDL_free(s);
		if (!want.width) return false;
		f.light = false;
		c = SDL_OpenCamera(id, &want);
		if (!c) { SDL_Log("camera: %s", SDL_GetError()); return false; }
		t = std::thread([this] { run(); });
		return true;
	}
	void run()
	{
		std::vector<uint8_t> b(f.bytes);
		while (on) {
			SDL_Surface *s = SDL_AcquireCameraFrame(c, nullptr);
			if (!s) { SDL_DelayNS(500000); continue; }
			if (s->format == SDL_PIXELFORMAT_NV12 && s->w == f.W && s->h == f.H && s->pixels) {
				const uint8_t *p = (const uint8_t *)s->pixels;
				if (s->pitch == f.W) f.push(p, f.bytes);
				else { // rows with something after them
					for (int y = 0; y < f.H * 3 / 2; y++) SDL_memcpy(b.data() + (size_t)y * f.W, p + (size_t)y * s->pitch, f.W);
					f.push(b.data(), f.bytes);
				}
			}
			SDL_ReleaseCameraFrame(c, s);
		}
	}
};

bool Camera::present() { return vita_camera() != 0; }

std::unique_ptr<Camera> Camera::open(Frames &f)
{
	auto c = std::make_unique<SdlCamera>(f);
	if (!c->start()) return nullptr;
	return c;
}
