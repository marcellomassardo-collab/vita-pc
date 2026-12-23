// The Vita's pictures (NV12), from the camera to whoever shows or saves them. There is no queue: a picture that
// arrives while another is being drawn replaces any older one still waiting.
#pragma once
#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <vector>

class Frames {
public:
	Frames(int w, int h);
	const int W, H;
	const size_t bytes;
	// "Light" 960x544: whole luma, colour with half the rows of NV12, 17% less to send, so no picture waits for the one
	// before it on USB 2.0. The plugin offers it as the NV12 size with the same bytes, 800x544.
	bool light = false;
	std::function<void()> wake; // called from the camera's thread at each picture
	std::atomic<uint64_t> count{0};
	std::atomic<int> dropped{0};

	void push(const uint8_t *p, size_t n); // one picture as the camera gives it
	const uint8_t *take(uint64_t *ns);     // the newest one to draw (good until the next take), or null
	bool copy(uint64_t &seen, std::vector<uint8_t> &out, int ms); // a newer one than `seen`, for photos and recordings

private:
	void put(uint8_t *d, const uint8_t *p) const;
	std::mutex mx, mc;
	std::condition_variable fresh;
	std::vector<uint8_t> slot[3], last;
	int ready = -1, writing = 0, reading = 2;
	uint64_t when = 0;
};

// PSP pictures come at 480x272 doubled by the Vita: an enlargement should start from the real picture.
class Halver {
public:
	bool doubled(const uint8_t *p, int W, int H);
	const uint8_t *halve(const uint8_t *p, int W, int H);
private:
	bool is = false;
	int votes = 0;
	std::vector<uint8_t> half;
};

// Many games draw smaller than the screen (720x408, 720x448...) and enlarge the picture themselves, in a straight line
// between two pixels. That can be undone: the size is recognised (once a second, on some rows and columns) and the
// picture the game really drew comes back, so an enlargement starts from its true pixels and not from blurred ones.
// Below a certain size super resolution does nothing, without saying so: a small picture (PSP, PlayStation, Saturn) reaches
// it already two or three times larger, blended.
class Enlarger {
public:
	static constexpr int LEAST_W = 640, LEAST_H = 352; // the smallest picture RTX Video Super Resolution was seen to work on
	static bool needed(int w, int h) { return w < LEAST_W || h < LEAST_H; }
	static int width(int w) { return (w * times(w, LEAST_W) + 15) / 16 * 16; }
	static int height(int h) { return (h * times(h, LEAST_H) + 1) / 2 * 2; }
	const uint8_t *enlarge(const uint8_t *p, int W, int H, int x, int y, int w, int h); // the rectangle, at width(w) x height(h)
private:
	static int times(int n, int least) { return (least + n - 1) / n; }
	std::vector<uint8_t> out;
	std::vector<int> at, part;
};

class Shrinker {
public:
	Shrinker(int W, int H);
	~Shrinker();
	bool find(const uint8_t *p, int &w, int &h); // the size it was drawn at (even numbers); false = the screen's own
	const uint8_t *shrink(const uint8_t *p, int w, int h);
private:
	struct Axis;
	static constexpr int AW = 800, AH = 448;
	bool arcade(const uint8_t *p);
	void colour(const uint8_t *p, int w, int h);
	const int W, H;
	std::unique_ptr<Axis> x, y;
	bool dots = false;
	int dots_votes = 0;
	struct Mix { int a, b, f; };
	std::vector<Mix> across, down, down_frame;
	int skip = 0, nw = 0, nh = 0, seen_w = 0, seen_h = 0, votes = 0;
	std::vector<uint8_t> out;
	std::vector<float> mid;
};

// While the window is open the emulators (Saturn, PS1, Flycast) send their picture 1:1, and say in row 0 where it is
// and the shape it is meant to be seen with: only that rectangle is drawn, so an enlargement starts from the real picture.
struct Mark {
	int x = 0, y = 0, w = 0, h = 0, an = 0, ad = 0; // an:ad 0:0 = the rectangle's own shape
	bool on() const { return w > 0; }
	double shape() const { return an && ad ? (double)an / ad : (double)w / h; }
	bool operator!=(const Mark &o) const { return x != o.x || y != o.y || w != o.w || h != o.h || an != o.an || ad != o.ad; }
};
Mark read_mark(const uint8_t *p, int W, int H);
// The file whose time the emulators watch (touched every 2 seconds while the window is open).
extern const char *const MARK_FILE;

// Full range BT.601 (what the Vita sends, as JPEG does) to RGB, for photos.
void to_rgb(const uint8_t *nv12, int W, int H, std::vector<uint8_t> &rgb);
