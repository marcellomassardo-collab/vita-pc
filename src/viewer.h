// The window with the Vita's screen. On Windows it draws by itself, on its own thread (viewer_win.cpp: Direct3D, RTX);
// elsewhere the main loop drives it (viewer_sdl.cpp).
#pragma once
#include "frames.h"
#include <atomic>
#include <memory>
#include <string>

union SDL_Event;

enum Button : uint32_t {
	UP = 1, DOWN = 2, LEFT = 4, RIGHT = 8, CROSS = 0x10, CIRCLE = 0x20, SQUARE = 0x40, TRIANGLE = 0x80,
	L1 = 0x100, R1 = 0x200, L2 = 0x400, R2 = 0x800, L3 = 0x1000, R3 = 0x2000, START = 0x4000, SELECT = 0x8000, PS = 0x10000
};

struct ViewOptions { bool top = false, vsync = true, rtx = true, stats = false; int monitor = 0; };

class Viewer {
public:
	static const int NO_TOUCH = -1;
	static std::unique_ptr<Viewer> open(Frames &f, const ViewOptions &o); // does not wait for the first picture
	virtual ~Viewer() {}
	virtual void close() = 0;  // ask; alive() says when it is done
	virtual void top(bool) = 0;
	virtual void vsync(bool) = 0;
	virtual void rtx(bool) {}
	virtual void title(const std::string &) = 0;
	virtual void event(const SDL_Event &) {}
	virtual void tick() {}
	bool alive() const { return on; }
	// What the keyboard and the mouse hold on the Vita while the window is in front.
	std::atomic<uint32_t> keys{0};
	std::atomic<int> touch{NO_TOUCH}; // x << 16 | y, in 1920x1088
	std::atomic<bool> photo{false}, record{false}, failed{false};
protected:
	static int touch_at(double x, double y, double cw, double ch, int W, int H, bool already); // window point -> touch
	std::atomic<bool> on{true};
};
