// The Vita's screen drawn with SDL: Metal on macOS, OpenGL or Vulkan on Linux.
#include "viewer.h"
#include "place.h"
#include <SDL3/SDL.h>
#include <algorithm>
#include <cmath>

struct Key { SDL_Keycode k; uint32_t b; };
static const Key KEYS[] = {{SDLK_LEFT, LEFT}, {SDLK_UP, UP}, {SDLK_RIGHT, RIGHT}, {SDLK_DOWN, DOWN}, {SDLK_X, CROSS}, {SDLK_C, CIRCLE}, {SDLK_S, SQUARE}, {SDLK_D, TRIANGLE},
	{SDLK_Q, L1}, {SDLK_E, R1}, {SDLK_1, L2}, {SDLK_3, R2}, {SDLK_RETURN, START}, {SDLK_BACKSPACE, SELECT}, {SDLK_P, PS}};

struct SdlViewer : Viewer {
	Frames &f;
	ViewOptions o;
	SDL_Window *w = nullptr;
	SDL_Renderer *r = nullptr;
	SDL_Texture *t = nullptr;
	inline static Uint32 frame_event = 0;
	Halver halver;
	Mark mark; // (the emulators' rectangle, or none)
	std::atomic<bool> waiting{false};
	bool full = false, dirty = true;
	int tw = 0, th = 0, n = 0;
	Uint64 sum = 0, worst = 0, t0 = SDL_GetTicksNS();

	SdlViewer(Frames &x, const ViewOptions &y) : f(x), o(y) {}
	Place start_at;
	~SdlViewer() { f.wake = nullptr; if (w && !full && !(SDL_GetWindowFlags(w) & SDL_WINDOW_MINIMIZED) && !(place_of(w) == start_at)) place_write("viewer", place_of(w)); if (t) SDL_DestroyTexture(t); if (r) SDL_DestroyRenderer(r); if (w) SDL_DestroyWindow(w); }
	bool start()
	{
		if (!frame_event) frame_event = SDL_RegisterEvents(1);
		SDL_WindowFlags g = SDL_WINDOW_RESIZABLE | SDL_WINDOW_HIGH_PIXEL_DENSITY | (o.top ? SDL_WINDOW_ALWAYS_ON_TOP : 0);
		w = SDL_CreateWindow("Vita Screen", 1280, 1280 * f.H / f.W, g);
		if (!w || !(r = SDL_CreateRenderer(w, nullptr))) { SDL_Log("viewer: %s", SDL_GetError()); return false; }
		SDL_Log("viewer: %s", SDL_GetRendererName(r));
		if (Place p; place_read("viewer", p) && place_seen(p)) { SDL_SetWindowSize(w, p.w, p.h); SDL_SetWindowPosition(w, p.x, p.y); }
		SDL_SyncWindow(w);
		start_at = place_of(w);
		SDL_SetRenderVSync(r, o.vsync ? 1 : 0);
		f.wake = [this] { if (!waiting.exchange(true)) { SDL_Event e = {}; e.type = frame_event; SDL_PushEvent(&e); } }; // (one at a time: no queue)
		return true;
	}
	void close() override { on = false; keys = 0; touch = NO_TOUCH; }
	void top(bool y) override { SDL_SetWindowAlwaysOnTop(w, y); }
	void title(const std::string &s) override { SDL_SetWindowTitle(w, s.c_str()); }
	void vsync(bool y) override { SDL_SetRenderVSync(r, y ? 1 : 0); }
	void point(float x, float y) { int cw, ch; SDL_GetWindowSize(w, &cw, &ch); touch = touch_at(x, y, cw, ch, f.W, f.H, touch != NO_TOUCH); }
	void event(const SDL_Event &e) override
	{
		SDL_Window *of = SDL_GetWindowFromEvent(&e);
		if (of != w) return;
		switch (e.type) {
		case SDL_EVENT_WINDOW_CLOSE_REQUESTED: close(); break;
		case SDL_EVENT_WINDOW_FOCUS_LOST: keys = 0; touch = NO_TOUCH; break;
		case SDL_EVENT_WINDOW_EXPOSED: case SDL_EVENT_WINDOW_PIXEL_SIZE_CHANGED: dirty = true; break;
		case SDL_EVENT_KEY_DOWN:
			if (!e.key.repeat) {
				if (e.key.key == SDLK_ESCAPE) close();
				if (e.key.key == SDLK_F11) { full = !full; SDL_SetWindowFullscreen(w, full); }
				if (e.key.key == SDLK_F2) photo = true;
				if (e.key.key == SDLK_F3) record = true;
			}
			[[fallthrough]];
		case SDL_EVENT_KEY_UP: for (auto &k : KEYS) if (k.k == e.key.key) { if (e.key.down) keys |= k.b; else keys &= ~k.b; } break;
		case SDL_EVENT_MOUSE_BUTTON_DOWN: if (e.button.button == SDL_BUTTON_LEFT) point(e.button.x, e.button.y); break;
		case SDL_EVENT_MOUSE_BUTTON_UP: if (e.button.button == SDL_BUTTON_LEFT) touch = NO_TOUCH; break;
		case SDL_EVENT_MOUSE_MOTION: if (touch != NO_TOUCH) point(e.motion.x, e.motion.y); break;
		}
	}
	void tick() override
	{
		waiting = false;
		Uint64 came = 0;
		const uint8_t *p = on ? f.take(&came) : nullptr;
		if (!p && !dirty) return;
		dirty = false;
		if (p) {
			mark = read_mark(p, f.W, f.H);
			bool two = !mark.on() && halver.doubled(p, f.W, f.H); // (a marked picture is already 1:1)
			int a = two ? f.W / 2 : f.W, b = two ? f.H / 2 : f.H;
			if (two) p = halver.halve(p, f.W, f.H);
			if (a != tw || b != th) {
				if (t) SDL_DestroyTexture(t);
				SDL_PropertiesID q = SDL_CreateProperties();
				SDL_SetNumberProperty(q, SDL_PROP_TEXTURE_CREATE_FORMAT_NUMBER, SDL_PIXELFORMAT_NV12);
				SDL_SetNumberProperty(q, SDL_PROP_TEXTURE_CREATE_COLORSPACE_NUMBER, SDL_COLORSPACE_JPEG); // full range, BT.601
				SDL_SetNumberProperty(q, SDL_PROP_TEXTURE_CREATE_ACCESS_NUMBER, SDL_TEXTUREACCESS_STREAMING);
				SDL_SetNumberProperty(q, SDL_PROP_TEXTURE_CREATE_WIDTH_NUMBER, a);
				SDL_SetNumberProperty(q, SDL_PROP_TEXTURE_CREATE_HEIGHT_NUMBER, b);
				t = SDL_CreateTextureWithProperties(r, q);
				SDL_DestroyProperties(q);
				if (!t) SDL_Log("viewer: %s", SDL_GetError());
				tw = a; th = b;
			}
			SDL_UpdateNVTexture(t, nullptr, p, a, p + (size_t)a * b, a);
		}
		SDL_SetRenderDrawColor(r, 0, 0, 0, 255);
		SDL_RenderClear(r);
		if (t) {
			int cw, ch;
			SDL_GetRenderOutputSize(r, &cw, &ch);
			const SDL_FRect src = mark.on() ? SDL_FRect{(float)mark.x, (float)mark.y, (float)mark.w, (float)mark.h} : SDL_FRect{0, 0, (float)tw, (float)th};
			const float pw = mark.on() ? src.h * (float)mark.shape() : src.w, ph = src.h; // (drawn with the shape it is meant to have)
			float s = std::min(cw / pw, ch / ph);
			SDL_FRect d = {std::round((cw - pw * s) / 2), std::round((ch - ph * s) / 2), std::round(pw * s), std::round(ph * s)};
			SDL_RenderTexture(r, t, &src, &d);
		}
		SDL_RenderPresent(r);
		if (p) { Uint64 k = SDL_GetTicksNS() - came; sum += k; worst = std::max(worst, k); n++; }
		if (o.stats && n && SDL_GetTicksNS() - t0 > 3000000000ull) {
			SDL_Log("%.1f fps, arrival to present %.2f ms (worst %.2f), replaced %d", n * 1e9 / (SDL_GetTicksNS() - t0), sum / 1e6 / n, worst / 1e6, f.dropped.exchange(0));
			t0 = SDL_GetTicksNS(); sum = worst = 0; n = 0;
		}
	}
};

std::unique_ptr<Viewer> Viewer::open(Frames &f, const ViewOptions &o)
{
	auto v = std::make_unique<SdlViewer>(f, o);
	if (!v->start()) return nullptr;
	return v;
}
