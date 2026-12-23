#include "controls.h"
#include "text.h"
#include <SDL3/SDL.h>
#include <algorithm>
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#endif

// l1 and r1 are the console's L and R; l2, r2, l3 and r3 only reach the games that know a pad.
static const char *NAMES[] = {"up", "down", "left", "right", "cross", "circle", "square", "triangle", "l1", "r1", "l2", "r2", "l3", "r3", "start", "select", "ps"};
static const char *SECOND[] = {"p2-up", "p2-down", "p2-left", "p2-right", "p2-cross", "p2-circle", "p2-square", "p2-triangle", "p2-l", "p2-r", nullptr, nullptr, nullptr, nullptr, "p2-start", "p2-select", nullptr};
static const struct { SDL_GamepadButton g; uint32_t b; } PAD[] = {
	{SDL_GAMEPAD_BUTTON_DPAD_UP, UP}, {SDL_GAMEPAD_BUTTON_DPAD_DOWN, DOWN}, {SDL_GAMEPAD_BUTTON_DPAD_LEFT, LEFT}, {SDL_GAMEPAD_BUTTON_DPAD_RIGHT, RIGHT},
	{SDL_GAMEPAD_BUTTON_SOUTH, CROSS}, {SDL_GAMEPAD_BUTTON_EAST, CIRCLE}, {SDL_GAMEPAD_BUTTON_WEST, SQUARE}, {SDL_GAMEPAD_BUTTON_NORTH, TRIANGLE},
	{SDL_GAMEPAD_BUTTON_LEFT_SHOULDER, L1}, {SDL_GAMEPAD_BUTTON_RIGHT_SHOULDER, R1}, {SDL_GAMEPAD_BUTTON_LEFT_STICK, L3}, {SDL_GAMEPAD_BUTTON_RIGHT_STICK, R3},
	{SDL_GAMEPAD_BUTTON_START, START}, {SDL_GAMEPAD_BUTTON_BACK, SELECT}, {SDL_GAMEPAD_BUTTON_GUIDE, PS}};
static const int DEAD = 6100, HALF = 16000, TRIGGER = 7700; // out of 32767

static bool sony(SDL_Gamepad *g)
{
	SDL_GamepadType t = SDL_GetRealGamepadType(g);
	return t == SDL_GAMEPAD_TYPE_PS3 || t == SDL_GAMEPAD_TYPE_PS4 || t == SDL_GAMEPAD_TYPE_PS5;
}

Controls::Controls(Line &l, std::function<void(std::string)> s) : line(l), say(std::move(s)) { t = std::thread([this] { run(); }); }
Controls::~Controls() { on = false; t.join(); }

void Controls::find_pads()
{
	for (size_t i = 0; i < pads.size();) if (SDL_GamepadConnected(pads[i])) i++; else { SDL_CloseGamepad(pads[i]); pads.erase(pads.begin() + i); }
	int n = 0;
	SDL_JoystickID *id = SDL_GetGamepads(&n);
	bool added = false;
	for (int i = 0; i < n; i++) {
		if (std::any_of(pads.begin(), pads.end(), [&](SDL_Gamepad *g) { return SDL_GetGamepadID(g) == id[i]; })) continue;
		if (SDL_Gamepad *g = SDL_OpenGamepad(id[i])) { SDL_Log("pad: %s", SDL_GetGamepadName(g)); pads.push_back(g); added = true; }
	}
	SDL_free(id);
	if (added) std::stable_sort(pads.begin(), pads.end(), [](SDL_Gamepad *a, SDL_Gamepad *b) { return sony(a) < sony(b); }); // Xbox first
}

// One of our windows is the one in use. Pads are heard in the background too: a game played on the PC drove the Vita as well.
static bool in_front()
{
#ifdef _WIN32
	DWORD p = 0;
	GetWindowThreadProcessId(GetForegroundWindow(), &p);
	return p == GetCurrentProcessId();
#else
	return SDL_GetKeyboardFocus() != nullptr;
#endif
}

Controls::Held Controls::read()
{
	Held h;
	if (paused) return h;
	{
		std::lock_guard<std::mutex> l(mx);
		if (view && view->alive()) { h.b[0] = view->keys; h.touch = view->touch; }
	}
	if (!in_front()) return h;
	for (size_t i = 0; i < pads.size(); i++) {
		SDL_Gamepad *g = pads[i];
		uint32_t b = 0;
		for (auto &k : PAD) if (SDL_GetGamepadButton(g, k.g)) b |= k.b;
		if (SDL_GetGamepadAxis(g, SDL_GAMEPAD_AXIS_LEFT_TRIGGER) > TRIGGER) b |= L2;
		if (SDL_GetGamepadAxis(g, SDL_GAMEPAD_AXIS_RIGHT_TRIGGER) > TRIGGER) b |= R2;
		int x[2] = {SDL_GetGamepadAxis(g, SDL_GAMEPAD_AXIS_LEFTX), SDL_GetGamepadAxis(g, SDL_GAMEPAD_AXIS_RIGHTX)}, y[2] = {SDL_GetGamepadAxis(g, SDL_GAMEPAD_AXIS_LEFTY), SDL_GetGamepadAxis(g, SDL_GAMEPAD_AXIS_RIGHTY)};
		if (two && i == 1) { // the second player: buttons only, the left stick is the d-pad; PS is the Vita's for either player
			if (x[0] < -HALF) b |= LEFT;
			if (x[0] > HALF) b |= RIGHT;
			if (y[0] < -HALF) b |= UP;
			if (y[0] > HALF) b |= DOWN;
			h.b[1] |= b & ~(uint32_t)(L2 | R2 | L3 | R3 | PS);
			h.b[0] |= b & PS;
		} else {
			h.b[0] |= b;
			for (int k = 0; k < 2; k++) if (h.stick[k] < 0 && (abs(x[k]) > DEAD || abs(y[k]) > DEAD)) h.stick[k] = ((x[k] + 32768) >> 8 & 0xf8) << 8 | ((y[k] + 32768) >> 8 & 0xf8);
		}
		bool down = false;
		float u = 0, v = 0;
		if (h.touch < 0 && SDL_GetNumGamepadTouchpads(g) > 0 && SDL_GetGamepadTouchpadFinger(g, 0, 0, &down, &u, &v, nullptr) && down) // the pad's touchpad = the front touch screen
			h.touch = std::clamp((int)(u * 1920), 0, 1919) << 16 | std::clamp((int)(v * 1088), 0, 1087);
	}
	return h;
}

std::string Controls::changes(const Held &a, const Held &b)
{
	std::string s;
	auto add = [&](const std::string &c) { if (!s.empty()) s += "; "; s += c; };
	for (int p = 0; p < 2; p++) for (int i = 0; i < 17; i++) {
		const char *n = (p ? SECOND : NAMES)[i];
		if (n && ((a.b[p] ^ b.b[p]) >> i & 1)) add((b.b[p] >> i & 1 ? "press " : "release ") + std::string(n));
	}
	const char *st[] = {"left-stick", "right-stick"};
	for (int k = 0; k < 2; k++) if (a.stick[k] != b.stick[k])
		add(b.stick[k] < 0 ? std::string("release ") + st[k] : std::string("press ") + st[k] + " " + std::to_string(b.stick[k] >> 8) + " " + std::to_string(b.stick[k] & 255));
	if (a.touch != b.touch) add(b.touch < 0 ? "release front-touch 0" : "press front-touch 0 " + std::to_string(b.touch >> 16) + " " + std::to_string(b.touch & 0xffff));
	return s;
}

void Controls::run()
{
	Held held; // what the Vita now holds
	for (int i = 0; on; i++) {
		SDL_Delay(4);
		SDL_UpdateGamepads();
		if (i % 250 == 0) find_pads();
		Held h = read();
		std::string c = changes(held, h);
		if (c.empty()) { line.rest(); continue; }
		try { line.cmd(c); held = h; }
		catch (std::exception &e) { // (not sent: the same change goes again next time)
			char b[300];
			SDL_snprintf(b, sizeof b, tr("Controls: %s"), e.what());
			say(b);
			SDL_Delay(500);
		}
	}
	std::string c = held.any() ? changes(held, Held()) : ""; // let go of anything still held, or it stays held on the Vita
	for (int i = 0; i < 3 && !c.empty(); i++) try { line.cmd(c); break; } catch (std::exception &) { SDL_Delay(300); }
	for (auto *g : pads) SDL_CloseGamepad(g);
}
