#include "frames.h"
#include <SDL3/SDL_timer.h>
#include <algorithm>
#include <chrono>
#include <cstdlib>
#include <cstring>

Frames::Frames(int w, int h) : W(w), H(h), bytes((size_t)w * h * 3 / 2)
{
	for (auto &s : slot) s.assign(bytes, 0);
	last.assign(bytes, 0);
}

void Frames::put(uint8_t *d, const uint8_t *p) const
{
	if (!light) { memcpy(d, p, bytes); return; }
	size_t Y = (size_t)W * H;
	int R = H / 4;
	memcpy(d, p, Y);
	d += Y; p += Y;
	// Each colour row sits between two NV12 rows: they are 3/4 of the near one and 1/4 of the next.
	for (int k = 0; k < R; k++) for (int j = 0; j < 2; j++) {
		const uint8_t *a = p + (size_t)k * W, *b = p + (size_t)std::clamp(k + (j ? 1 : -1), 0, R - 1) * W;
		uint8_t *o = d + (size_t)(2 * k + j) * W;
		for (int x = 0; x < W; x++) o[x] = (uint8_t)((3 * a[x] + b[x] + 2) >> 2);
	}
}

void Frames::push(const uint8_t *p, size_t n)
{
	if (n < (light ? (size_t)W * H * 5 / 4 : bytes)) return; // (a picture cut short is not shown)
	put(slot[writing].data(), p);
	{
		std::lock_guard<std::mutex> l(mx);
		int old = ready;
		ready = writing; when = SDL_GetTicksNS();
		if (old >= 0) { dropped++; writing = old; } else writing = 3 - ready - reading;
	}
	if (wake) wake();
	{ std::lock_guard<std::mutex> l(mc); put(last.data(), p); count++; }
	fresh.notify_all();
}

const uint8_t *Frames::take(uint64_t *ns)
{
	std::lock_guard<std::mutex> l(mx);
	if (ready < 0) return nullptr;
	reading = ready; ready = -1;
	if (ns) *ns = when;
	return slot[reading].data();
}

bool Frames::copy(uint64_t &seen, std::vector<uint8_t> &out, int ms)
{
	std::unique_lock<std::mutex> l(mc);
	if (!fresh.wait_for(l, std::chrono::milliseconds(ms), [&] { return count != seen; })) return false;
	seen = count; out = last;
	return true;
}

// Seen from the edges: in a doubled picture there are none inside a pair of columns or rows, only between pairs.
bool Halver::doubled(const uint8_t *p, int W, int H)
{
	int in = 0, out = 0;
	const int T = 24;
	for (int y = 0; y + 2 < H; y += 4) {
		const uint8_t *a = p + (size_t)y * W, *b = a + W, *c = b + W;
		for (int x = 0; x + 2 < W; x += 2) {
			in += (abs(a[x] - a[x + 1]) > T) + (abs(a[x] - b[x]) > T);
			out += (abs(a[x + 1] - a[x + 2]) > T) + (abs(b[x] - c[x]) > T);
		}
	}
	bool now = in + out < 100 ? is : in * 4 < out;
	votes = now != is ? votes + 1 : 0;
	if (votes >= 3) { is = now; votes = 0; }
	return is;
}

const uint8_t *Halver::halve(const uint8_t *p, int W, int H)
{
	int w = W / 2, h = H / 2;
	half.resize((size_t)w * h * 3 / 2);
	uint8_t *o = half.data();
	const uint8_t *c = p + (size_t)W * H;
	for (int y = 0; y < h; y++, o += w) {
		const uint8_t *a = p + (size_t)2 * y * W, *b = a + W;
		for (int x = 0; x < w; x++) o[x] = (uint8_t)((a[2 * x] + a[2 * x + 1] + b[2 * x] + b[2 * x + 1] + 2) >> 2);
	}
	for (int y = 0; y < h / 2; y++, o += w) {
		const uint8_t *a = c + (size_t)2 * y * W, *b = a + W;
		for (int x = 0; x < w; x += 2) for (int k = 0; k < 2; k++)
			o[x + k] = (uint8_t)((a[2 * x + k] + a[2 * x + 2 + k] + b[2 * x + k] + b[2 * x + 2 + k] + 2) >> 2);
	}
	return half.data();
}

// 80 cells of 4 pixels (lit = 1: white before, dark gray now): A5 5A, x y w h in 11 bits, shape an:ad in 6 bits, the sum of the bytes.
const char *const MARK_FILE = "ux0:data/vita_pc/vsr";
Mark read_mark(const uint8_t *p, int W, int H)
{
	Mark m;
	if (W < 320) return m;
	uint8_t b[10] = {};
	for (int i = 0; i < 80; i++) if (p[4 * i + 2] > 32) b[i / 8] |= 0x80 >> (i % 8);
	if (b[0] != 0xA5 || b[1] != 0x5A) return m;
	uint8_t sum = 0;
	for (int i = 0; i < 9; i++) sum += b[i];
	if (sum != b[9]) return m;
	uint64_t q = 0;
	for (int i = 0; i < 7; i++) q = q << 8 | b[2 + i];
	q <<= 8;
	int x = (int)(q >> 53 & 2047), y = (int)(q >> 42 & 2047), w = (int)(q >> 31 & 2047), h = (int)(q >> 20 & 2047);
	if (w < 16 || h < 16 || x + w > W || y + h > H) return m;
	m.x = x; m.y = y; m.w = w; m.h = h; m.an = (int)(q >> 14 & 63); m.ad = (int)(q >> 8 & 63);
	return m;
}

void to_rgb(const uint8_t *n, int W, int H, std::vector<uint8_t> &rgb)
{
	rgb.resize((size_t)W * H * 3);
	const uint8_t *c = n + (size_t)W * H;
	auto at = [&](int x, int y, int k) { return (int)c[(size_t)std::clamp(y, 0, H / 2 - 1) * W + std::clamp(x, 0, W / 2 - 1) * 2 + k]; };
	auto byte = [](float v) { return (uint8_t)std::clamp(v + .5f, 0.f, 255.f); };
	uint8_t *o = rgb.data();
	for (int y = 0; y < H; y++) for (int x = 0; x < W; x++, o += 3) {
		// colour samples sit in the middle of each 2x2: 9, 3, 3 and 1 sixteenths of the nearest four
		int cx = x >> 1, cy = y >> 1, nx = cx + (x & 1 ? 1 : -1), ny = cy + (y & 1 ? 1 : -1);
		float uv[2];
		for (int k = 0; k < 2; k++) uv[k] = (9 * at(cx, cy, k) + 3 * at(nx, cy, k) + 3 * at(cx, ny, k) + at(nx, ny, k)) / 16.f - 128;
		float l = n[(size_t)y * W + x];
		o[0] = byte(l + 1.402f * uv[1]);
		o[1] = byte(l - .344136f * uv[0] - .714136f * uv[1]);
		o[2] = byte(l + 1.772f * uv[0]);
	}
}
