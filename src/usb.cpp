#include "usb.h"
#include "text.h"
#include <SDL3/SDL.h>
#include <algorithm>
#include <cstring>
#include <filesystem>
#include <fstream>

namespace fs = std::filesystem;
enum : uint32_t { PING, COMMAND, GET, PUT, LIST, STAT, MKDIR, REMOVE, RENAME };
static const size_t BLOCK = 512, CHUNK = 64 * 1024, PIECE = 10 * BLOCK;
#pragma pack(push, 1)
struct Request { char magic[4]; uint32_t sequence, op, flags; uint64_t size, offset; char text[480]; };
struct Answer { char magic[4]; uint32_t sequence; int32_t result; uint32_t flags; uint64_t size, offset; };
#pragma pack(pop)
static_assert(sizeof(Request) == 512 && sizeof(Answer) == 32, "wire format");
std::atomic<uint64_t> usb_moved{0};

static double now() { return SDL_GetTicksNS() / 1e9; }

Vita::Vita()
{
	const char *one = SDL_getenv("VCUSB_PORT");
	std::vector<std::string> ports = one ? std::vector<std::string>{one} : Port::find();
	if (ports.empty()) throw UsbError(tr("Vita not found on USB"));
	// A port left behind by an earlier connection can still be listed: try each one.
	for (size_t i = 0; i < ports.size(); i++) {
		bool final = i + 1 == ports.size();
		try {
			port = Port::open(ports[i]);
			SDL_Time t = 0;
			SDL_GetCurrentTime(&t);
			sequence = (uint32_t)(t / 1000000) & 0xffffff;
			for (int k = 0, n = final ? 8 : 2; k < n; k++)
				try { request(PING, "", 0, 1.5); return; } catch (UsbError &) { if (k == n - 1) throw; }
		} catch (UsbError &) { port.reset(); if (final) throw; }
	}
}

void Vita::read(void *p, size_t n, double timeout)
{
	double end = now() + timeout;
	uint8_t *d = (uint8_t *)p;
	while (n) {
		size_t g = port->read(d, std::min(n, (size_t)1 << 18));
		if (g) { d += g; n -= g; end = now() + timeout; usb_moved = SDL_GetTicks(); }
		else if (now() > end) throw UsbError(tr("The Vita does not answer"));
	}
}

Vita::Reply Vita::reply(double timeout) // skips anything left from before
{
	double end = now() + timeout;
	uint8_t b[sizeof(Answer)];
	size_t have = 0;
	for (;;) {
		read(b + have, sizeof b - have, std::max(end - now(), .1));
		Answer a;
		memcpy(&a, b, sizeof a);
		if (!memcmp(a.magic, "VCR1", 4) && a.sequence == sequence) {
			if (a.result < 0) { char t[32]; SDL_snprintf(t, sizeof t, "0x%08X", (unsigned)a.result); throw UsbError(t); }
			return {a.result, a.size};
		}
		memmove(b, b + 1, sizeof b - 1);
		have = sizeof b - 1;
		if (now() > end) throw UsbError(tr("The Vita does not answer"));
	}
}

Vita::Reply Vita::request(uint32_t op, const std::string &text, uint64_t size, double timeout)
{
	Request r = {};
	if (text.size() >= sizeof r.text) throw UsbError("text too long");
	memcpy(r.magic, "VCU1", 4);
	r.sequence = ++sequence; r.op = op; r.size = size;
	memcpy(r.text, text.data(), text.size());
	port->write(&r, sizeof r);
	return reply(timeout);
}

void Vita::stream(uint64_t size, const std::function<void(const uint8_t *, size_t)> &f)
{
	uint8_t ack[BLOCK] = {'V', 'C', 'A', '1'}, b[PIECE];
	for (uint64_t left = size; left;) {
		size_t n = (size_t)std::min<uint64_t>(left, PIECE);
		read(b, n, 20);
		port->write(ack, sizeof ack);
		left -= n;
		f(b, n);
	}
	if (size && size % BLOCK == 0) read(b, 1, 5);
}

std::string Vita::data(uint32_t op, const std::string &text)
{
	std::string s;
	stream(request(op, text, 0, 60).size, [&](const uint8_t *p, size_t n) { s.append((const char *)p, n); });
	return s;
}

std::string Vita::command(const std::string &text) { return data(COMMAND, text); }
bool Vita::is_dir(const std::string &path) { return request(STAT, path).result == 1; }
void Vita::remove(const std::string &path) { request(REMOVE, path); }
void Vita::rename(const std::string &from, const std::string &to) { request(RENAME, from + std::string(1, '\0') + to); }

std::vector<Entry> Vita::list(const std::string &path)
{
	std::vector<Entry> v;
	std::string s = data(LIST, path);
	for (size_t i = 0; i < s.size();) {
		size_t e = std::min(s.find('\n', i), s.size());
		std::string l = s.substr(i, e - i);
		i = e + 1;
		size_t a = l.find('\t'), b = a == std::string::npos ? a : l.find('\t', a + 1);
		if (b == std::string::npos) continue;
		std::string name = l.substr(b + 1);
		if (!name.empty() && name.back() == '\r') name.pop_back();
		v.push_back({l[0] == 'd', strtoull(l.c_str() + a + 1, nullptr, 10), name});
	}
	return v;
}

void Vita::make_dir(const std::string &path)
{
	for (size_t i = path.find('/');; i = path.find('/', i + 1)) {
		std::string p = path.substr(0, i);
		if (!p.empty() && p.back() != ':' && p.back() != '/') {
			bool there = true;
			try { request(STAT, p); } catch (UsbError &) { there = false; }
			if (!there) request(MKDIR, p);
		}
		if (i == std::string::npos) break;
	}
}

void Vita::get(const std::string &path, const std::string &local)
{
	uint64_t size = request(GET, path).size;
	fs::path end = fs::u8path(local), part = fs::u8path(local + ".part");
	std::ofstream f(part, std::ios::binary);
	std::error_code e;
	try { stream(size, [&](const uint8_t *p, size_t n) { f.write((const char *)p, n); }); } // (all of it is read even if the disk fails: the line stays in step)
	catch (...) { f.close(); fs::remove(part, e); throw; }
	f.close();
	if (!f) { fs::remove(part, e); throw UsbError("cannot write " + local); }
	fs::rename(part, end, e);
	if (e) { fs::remove(end, e); fs::rename(part, end); }
}

void Vita::put(const std::string &local, const std::string &path)
{
	fs::path l = fs::u8path(local);
	std::ifstream f(l, std::ios::binary);
	if (!f) throw UsbError("cannot read " + local);
	uint64_t left = fs::file_size(l);
	request(PUT, path, left);
	std::vector<char> b(CHUNK);
	while (left) {
		size_t n = (size_t)std::min<uint64_t>(left, CHUNK);
		if (!f.read(b.data(), n)) throw UsbError("file changed while sending");
		left -= n;
		size_t whole = (n + BLOCK - 1) / BLOCK * BLOCK;
		memset(b.data() + n, 0, whole - n);
		port->write(b.data(), whole);
		usb_moved = SDL_GetTicks();
	}
	reply(60);
}

std::string Line::cmd(const std::string &c)
{
	std::lock_guard<std::mutex> l(mx);
	for (int turn = 0;; turn++)
		try {
			if (!v) v = std::make_unique<Vita>();
			last = SDL_GetTicks();
			return v->command(c);
		} catch (std::exception &) { v.reset(); if (turn) throw; }
}

void Line::use(const std::function<void(Vita &)> &f)
{
	std::lock_guard<std::mutex> l(mx);
	try {
		if (!v) v = std::make_unique<Vita>();
		f(*v);
		last = SDL_GetTicks();
	} catch (std::exception &) { v.reset(); throw; } // (a transfer cut in the middle leaves the line out of step)
}

void Line::rest()
{
	if (!mx.try_lock()) return;
	if (v && SDL_GetTicks() - last > 3000) v.reset();
	mx.unlock();
}

void Line::mark(const std::string &path)
{
	std::lock_guard<std::mutex> l(mx);
	const bool mine = !v; // (every 2 seconds: kept open, other programs would always find the port busy)
	try {
		if (!v) v = std::make_unique<Vita>();
		if (!folder) { v->make_dir(path.substr(0, path.rfind('/'))); folder = true; }
		const std::string local = (fs::temp_directory_path() / "vita_mark.txt").u8string();
		{ std::ofstream o(fs::u8path(local)); o << SDL_GetTicks() << "\n"; }
		v->put(local, path);
	} catch (std::exception &) { v.reset(); throw; }
	if (mine) v.reset();
}

void Line::close() { std::lock_guard<std::mutex> l(mx); v.reset(); }
