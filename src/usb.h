// Talks to vitacompanion over the USB serial port: commands, buttons and files.
#pragma once
#include <atomic>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <stdexcept>
#include <string>
#include <vector>

struct UsbError : std::runtime_error { using std::runtime_error::runtime_error; };

extern std::atomic<uint64_t> usb_moved; // when something last went through the cable (SDL ticks)

struct Port { // one per system (port_win.cpp, port_unix.cpp)
	virtual ~Port() {}
	virtual size_t read(void *p, size_t n) = 0; // what is there, or 0 after a second
	virtual void write(const void *p, size_t n) = 0;
	static std::unique_ptr<Port> open(const std::string &name);
	static std::vector<std::string> find();
};

struct Entry { bool dir; uint64_t size; std::string name; };

class Vita {
public:
	Vita();
	std::string command(const std::string &text);
	std::vector<Entry> list(const std::string &path);
	bool is_dir(const std::string &path);
	void make_dir(const std::string &path); // with the folders above it
	void remove(const std::string &path); // a file or an empty folder
	void rename(const std::string &from, const std::string &to);
	void get(const std::string &path, const std::string &local);
	void put(const std::string &local, const std::string &path);
private:
	struct Reply { int32_t result; uint64_t size; };
	Reply request(uint32_t op, const std::string &text, uint64_t size = 0, double timeout = 20);
	Reply reply(double timeout);
	void read(void *p, size_t n, double timeout);
	void stream(uint64_t size, const std::function<void(const uint8_t *, size_t)> &f);
	std::string data(uint32_t op, const std::string &text);
	std::unique_ptr<Port> port;
	uint32_t sequence = 0;
};

// The one connection of the program: opened when needed, let go after 3 quiet seconds.
class Line {
public:
	std::string cmd(const std::string &c);
	void use(const std::function<void(Vita &)> &f);
	void rest();
	void mark(const std::string &path); // a tiny file with a new time, the line let go at once if it was not open
	void close();
private:
	std::mutex mx;
	std::unique_ptr<Vita> v;
	uint64_t last = 0;
	bool folder = false;
};
