// Keyboard, mouse and gamepads to the Vita's buttons. Only the changes are sent.
#pragma once
#include "usb.h"
#include "viewer.h"
#include <SDL3/SDL_gamepad.h>
#include <thread>

class Controls {
public:
	Controls(Line &l, std::function<void(std::string)> say);
	~Controls();
	void window(Viewer *v) { std::lock_guard<std::mutex> l(mx); view = v; } // null: only the pads
	std::atomic<bool> two{false};    // two players: Xbox pad = player 1, DualSense = player 2
	std::atomic<bool> paused{false}; // lets go of everything (while files use the line)
private:
	struct Held {
		uint32_t b[2] = {0, 0};
		int stick[2] = {-1, -1}, touch = -1; // x << 8 | y; x << 16 | y
		bool any() const { return b[0] || b[1] || stick[0] >= 0 || stick[1] >= 0 || touch >= 0; }
	};
	Held read();
	static std::string changes(const Held &from, const Held &to);
	void find_pads();
	void run();
	Line &line;
	std::function<void(std::string)> say;
	std::mutex mx;
	Viewer *view = nullptr;
	std::vector<SDL_Gamepad *> pads;
	std::atomic<bool> on{true};
	std::thread t;
};
