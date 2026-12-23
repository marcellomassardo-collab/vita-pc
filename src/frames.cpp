#include "frames.h"
#include <SDL3/SDL_timer.h>
#include <algorithm>
#include <chrono>
#include <cmath>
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

const uint8_t *Enlarger::enlarge(const uint8_t *p, int W, int H, int x, int y, int w, int h)
{
	const int ow = width(w), oh = height(h);
	out.resize((size_t)ow * oh * 3 / 2);
	at.resize(ow); part.resize(ow);
	// one plane with n values a pixel, from the rectangle x y w h (in its own pixels) to dw x dh
	auto plane = [&](const uint8_t *s, int n, float x, float y, float w, float h, uint8_t *o, int dw, int dh) {
		const int x1 = (int)std::ceil(x + w) - 1, y1 = (int)std::ceil(y + h) - 1, xa = (int)x, ya = (int)y;
		for (int i = 0; i < dw; i++) {
			float t = std::clamp(x + (i + .5f) * w / dw - .5f, (float)xa, (float)x1);
			at[i] = std::max(std::min((int)t, x1 - 1), xa); part[i] = (int)((t - at[i]) * 64 + .5f);
		}
		for (int j = 0; j < dh; j++, o += dw * n) {
			float t = std::clamp(y + (j + .5f) * h / dh - .5f, (float)ya, (float)y1);
			const int k = std::max(std::min((int)t, y1 - 1), ya), f = (int)((t - k) * 64 + .5f);
			const uint8_t *a = s + (size_t)k * W, *b = a + W;
			for (int i = 0; i < dw; i++) for (int c = 0; c < n; c++) {
				const int q = at[i] * n + c, g = part[i];
				o[i * n + c] = (uint8_t)(((a[q] * (64 - g) + a[q + n] * g) * (64 - f) + (b[q] * (64 - g) + b[q + n] * g) * f + 2048) >> 12);
			}
		}
	};
	plane(p, 1, (float)x, (float)y, (float)w, (float)h, out.data(), ow, oh);
	plane(p + (size_t)W * H, 2, x / 2.f, y / 2.f, w / 2.f, h / 2.f, out.data() + (size_t)ow * oh, ow / 2, oh / 2);
	return out.data();
}

// One direction of the picture: for each size m, the enlargement E (N x m, two weights a row) and what undoes it,
// (E'E)^-1 E'. E'E has three diagonals, so it is solved directly and no large matrix is kept.
struct Shrinker::Axis {
	struct Size {
		int m;
		std::vector<int> k;   // N: the first of the two pixels
		std::vector<float> f; // N: the weight of the second
		std::vector<float> d, e, l; // the factors of E'E: diagonal, beside it, and their ratio
	};
	int N;
	std::vector<Size> sizes;
	Axis(int n, std::initializer_list<int> ms) : N(n)
	{
		for (int m : ms) {
			Size s;
			s.m = m; s.k.resize(n); s.f.resize(n);
			std::vector<double> a(m, 0), b(m, 0);
			for (int i = 0; i < n; i++) {
				double t = std::clamp((i + .5) * m / n - .5, 0., m - 1.);
				int k = std::min((int)t, m - 2);
				double f = t - k;
				s.k[i] = k; s.f[i] = (float)f;
				a[k] += (1 - f) * (1 - f); a[k + 1] += f * f; b[k] += f * (1 - f);
			}
			s.d.resize(m); s.e.resize(m); s.l.resize(m);
			double d = a[0], l = 0;
			for (int j = 0; j < m; j++) {
				if (j) { l = b[j - 1] / d; d = a[j] - l * b[j - 1]; }
				s.d[j] = (float)(1 / d); s.l[j] = (float)l; s.e[j] = (float)(b[j] / d);
			}
			sizes.push_back(std::move(s));
		}
	}
	const Size *of(int m) const { for (auto &s : sizes) if (s.m == m) return &s; return nullptr; }
	static void undo(const Size &s, const float *in, int n, float *o)
	{
		std::fill(o, o + s.m, 0.f);
		for (int i = 0; i < n; i++) { int k = s.k[i]; float v = in[i] * s.f[i]; o[k] += in[i] - v; o[k + 1] += v; }
		for (int j = 1; j < s.m; j++) o[j] -= s.l[j] * o[j - 1];
		o[s.m - 1] *= s.d[s.m - 1];
		for (int j = s.m - 2; j >= 0; j--) o[j] = o[j] * s.d[j] - s.e[j] * o[j + 1];
	}
	// How badly the enlargement of each size explains these lines (n of them, N long); false when they say nothing.
	bool errors(const std::vector<float> &lines, int n, std::vector<double> &e) const
	{
		double detail = 0;
		for (int r = 0; r < n; r++) for (int i = 2; i < N; i++) detail += std::fabs(lines[r * N + i] - 2 * lines[r * N + i - 1] + lines[r * N + i - 2]);
		detail /= (double)n * N;
		if (detail < .5) return false; // (a dark or empty picture)
		std::vector<float> o(N);
		e.clear();
		for (auto &s : sizes) {
			double sum = 0;
			for (int r = 0; r < n; r++) {
				const float *a = &lines[r * N];
				undo(s, a, N, o.data());
				for (int i = 0; i < N; i++) { float v = o[s.k[i]] * (1 - s.f[i]) + o[s.k[i] + 1] * s.f[i] - a[i]; sum += v * v; }
			}
			e.push_back(std::sqrt(sum / ((double)n * N)) / detail);
		}
		return true;
	}
};

// What games draw at. A size is believed when one direction shows it plainly and the other does not deny it (the game's
// own effects can hide it in one). The last size of each direction is there to compare: almost every picture fits it.
static const int DRAWN[][2] = {{640, 352}, {640, 362}, {640, 368}, {640, 384}, {672, 384}, {704, 384}, {704, 400}, {704, 448},
	{720, 408}, {720, 448}, {736, 416}, {768, 448}, {768, 480}, {800, 448}, {800, 480}};

Shrinker::Shrinker(int w, int h) : W(w), H(h)
{
	if (w != 960 || h != 544) return;
	x.reset(new Axis(960, {640, 672, 704, 720, 736, 768, 800, 864}));
	y.reset(new Axis(544, {352, 362, 368, 384, 400, 408, 416, 448, 480, 496}));
}
Shrinker::~Shrinker() = default;

bool Shrinker::find(const uint8_t *p, int &w, int &h)
{
	if (!x) return false;
	if (arcade(p)) { w = AW; h = AH; return true; }
	if (--skip <= 0) {
		skip = votes ? 10 : 30;
		const int R = 40;
		std::vector<float> a((size_t)R * W), b((size_t)R * H);
		for (int r = 0; r < R; r++) {
			const uint8_t *q = p + (size_t)(r * H / R + 5) * W;
			for (int i = 0; i < W; i++) a[(size_t)r * W + i] = q[i];
			const uint8_t *c = p + r * W / R + 7;
			for (int i = 0; i < H; i++) b[(size_t)r * H + i] = c[(size_t)i * W];
		}
		std::vector<double> ex, ey;
		if (x->errors(a, R, ex) && y->errors(b, R, ey)) {
			int bw = 0, bh = 0;
			double least = 1e9;
			for (auto &d : DRAWN) {
				double u = ex[x->of(d[0]) - x->sizes.data()], v = ey[y->of(d[1]) - y->sizes.data()], u0 = ex.back(), v0 = ey.back();
				bool plain = (u < .16 && u < u0 * .7) || (v < .16 && v < v0 * .7), fits = u < .24 && v < .24 && u < u0 * 1.4 && v < v0 * 1.4;
				if (plain && fits && u + v < least) { least = u + v; bw = d[0]; bh = d[1]; }
			}
			const int patience = nw ? 12 : 3; // (one odd scene is no reason to leave a size already found)
			if (bw == nw && bh == nh) votes = 0;
			else if (votes && bw == seen_w && bh == seen_h) { if (++votes >= patience) { nw = bw; nh = bh; votes = 0; } }
			else { seen_w = bw; seen_h = bh; votes = 1; }
		}
	}
	w = nw; h = nh;
	return nw > 0;
}

// The Neo Geo collections (Metal Slug 3...) draw the arcade's 304x224 dots over 738x544, from column 111, each two or three
// pixels wide with nothing in between, and a painted frame at the sides. Super resolution takes such blocks for detail and
// keeps them. It gets 800x448 instead, about two pixels a dot and blended between dots (under some 360 lines it does nothing).
static const int AX = 111, ADOTS = 304, AROWS = 224, APIX = 738;
static int dot(int px) { return (2 * (px - AX) + 1) * ADOTS / (2 * APIX); } // the dot a column shows
static int dot_row(int py, int H) { return (2 * py + 1) * AROWS / (2 * H); }

bool Shrinker::arcade(const uint8_t *p)
{
	int in = 0, out = 0;
	const int T = 16;
	for (int r = 3; r + 1 < H; r += 9) { // edges must fall between the dots, never inside one
		const uint8_t *a = p + (size_t)r * W;
		const bool same = dot_row(r, H) == dot_row(r + 1, H);
		for (int i = AX; i + 1 < AX + APIX; i++) {
			if (abs(a[i] - a[i + 1]) > T) ++(dot(i) == dot(i + 1) ? in : out);
			if (abs(a[i] - a[i + W]) > T) ++(same ? in : out);
		}
	}
	const bool now = in + out < 150 ? dots : in * 20 < out; // (elsewhere more than half of them would be inside)
	dots_votes = now != dots ? dots_votes + 1 : 0;
	if (dots_votes >= (dots ? 12 : 4)) { dots = now; dots_votes = 0; }
	return dots;
}

const uint8_t *Shrinker::shrink(const uint8_t *p, int w, int h)
{
	if (dots) {
		out.resize((size_t)w * h * 3 / 2);
		if (across.empty()) {
			// where between two pixels, or between the middles of two dots, a new one falls (weights in 1/64)
			auto between = [](double t, int n, auto pixel) { t = std::clamp(t, 0., n - 1.); int k = std::min((int)t, n - 2); return Mix{pixel(k), pixel(k + 1), (int)std::lround((t - k) * 64)}; };
			auto itself = [](int k) { return k; };
			for (int i = 0; i < w; i++) {
				const double at = (i + .5) * W / w;
				if (at < AX || at >= AX + APIX) across.push_back(between(at - .5, W, itself));
				else across.push_back(between((at - AX) * ADOTS / APIX - .5, ADOTS, [](int k) { return AX + (int)((k + .5) * APIX / ADOTS); }));
			}
			for (int j = 0; j < h; j++) {
				down.push_back(between((j + .5) * AROWS / h - .5, AROWS, [this](int k) { return (int)((k + .5) * H / AROWS); }));
				down_frame.push_back(between((j + .5) * H / h - .5, H, itself));
			}
		}
		for (int j = 0; j < h; j++) {
			uint8_t *o = &out[(size_t)j * w];
			for (int i = 0; i < w; i++) {
				const Mix &m = across[i], &n = m.a < AX || m.a >= AX + APIX ? down_frame[j] : down[j];
				const uint8_t *a = p + (size_t)n.a * W, *b = p + (size_t)n.b * W;
				o[i] = (uint8_t)(((a[m.a] * (64 - m.f) + a[m.b] * m.f) * (64 - n.f) + (b[m.a] * (64 - m.f) + b[m.b] * m.f) * n.f + 2048) >> 12);
			}
		}
		colour(p, w, h);
		return out.data();
	}
	const Axis::Size &sx = *x->of(w), &sy = *y->of(h);
	out.resize((size_t)w * h * 3 / 2);
	mid.assign((size_t)(h + 1) * W, 0.f);
	// down the columns, a whole row at a time
	for (int i = 0; i < H; i++) {
		const uint8_t *a = p + (size_t)i * W;
		float *o = &mid[(size_t)sy.k[i] * W], *n = o + W;
		const float f = sy.f[i], g = 1 - f;
		for (int j = 0; j < W; j++) { float v = a[j]; o[j] += v * g; n[j] += v * f; }
	}
	for (int j = 1; j < h; j++) { float *o = &mid[(size_t)j * W], *n = o - W; const float l = sy.l[j]; for (int i = 0; i < W; i++) o[i] -= l * n[i]; }
	for (int j = h - 1; j >= 0; j--) {
		float *o = &mid[(size_t)j * W], *n = o + W;
		const float d = sy.d[j], e = j < h - 1 ? sy.e[j] : 0;
		for (int i = 0; i < W; i++) o[i] = o[i] * d - e * n[i];
	}
	// along the rows, eight rows at a time (each step waits for the one before it, but the rows do not)
	const int R = 8;
	std::vector<float> l((size_t)w * R);
	for (int j = 0; j < h; j += R) {
		std::fill(l.begin(), l.end(), 0.f);
		const float *in[R];
		for (int r = 0; r < R; r++) in[r] = &mid[(size_t)std::min(j + r, h) * W]; // (row h is spare)
		for (int i = 0; i < W; i++) {
			float *o = &l[(size_t)sx.k[i] * R], t[R];
			const float f = sx.f[i];
			for (int r = 0; r < R; r++) t[r] = in[r][i];
			for (int r = 0; r < R; r++) { float v = t[r] * f; o[r] += t[r] - v; o[r + R] += v; }
		}
		for (int i = 1; i < w; i++) { float *o = &l[(size_t)i * R]; const float g = sx.l[i]; for (int r = 0; r < R; r++) o[r] -= g * o[r - R]; }
		for (int r = 0; r < R; r++) l[(size_t)(w - 1) * R + r] *= sx.d[w - 1];
		for (int i = w - 2; i >= 0; i--) { float *o = &l[(size_t)i * R]; const float d = sx.d[i], e = sx.e[i]; for (int r = 0; r < R; r++) o[r] = o[r] * d - e * o[r + R]; }
		for (int r = 0; r < R && j + r < h; r++) {
			uint8_t *o = &out[(size_t)(j + r) * w];
			for (int i = 0; i < w; i++) o[i] = (uint8_t)(int)std::min(std::max(l[(size_t)i * R + r] + .5f, 0.f), 255.f);
		}
	}
	colour(p, w, h);
	return out.data();
}

// colour has a quarter of the samples: brought to the new size, nothing to undo
void Shrinker::colour(const uint8_t *p, int w, int h)
{
	const uint8_t *c = p + (size_t)W * H;
	const int CW = W / 2, CH = H / 2, cw = w / 2, chh = h / 2;
	for (int j = 0; j < chh; j++) {
		float ty = std::clamp((j + .5f) * CH / chh - .5f, 0.f, CH - 1.f);
		int y0 = std::min((int)ty, CH - 2), fy = (int)((ty - y0) * 64);
		const uint8_t *a = c + (size_t)y0 * W, *b = a + W;
		uint8_t *o = &out[(size_t)w * h + (size_t)j * w];
		for (int i = 0; i < cw; i++) {
			float tx = std::clamp((i + .5f) * CW / cw - .5f, 0.f, CW - 1.f);
			int x0 = std::min((int)tx, CW - 2), fx = (int)((tx - x0) * 64);
			for (int k = 0; k < 2; k++) {
				int q = 2 * x0 + k;
				o[2 * i + k] = (uint8_t)(((a[q] * (64 - fx) + a[q + 2] * fx) * (64 - fy) + (b[q] * (64 - fx) + b[q + 2] * fx) * fy + 2048) >> 12);
			}
		}
	}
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
