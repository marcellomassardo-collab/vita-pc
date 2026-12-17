#include "usb.h"
#include <algorithm>
#include <cerrno>
#include <cstring>
#include <fcntl.h>
#include <filesystem>
#include <poll.h>
#include <termios.h>
#include <unistd.h>

struct UnixPort : Port {
	int f;
	explicit UnixPort(const std::string &name)
	{
		f = ::open(name.c_str(), O_RDWR | O_NOCTTY | O_NONBLOCK);
		if (f < 0) throw UsbError(name + ": " + strerror(errno) + (errno == EACCES ? " (sudo usermod -aG dialout $USER)" : ""));
		termios t;
		if (!tcgetattr(f, &t)) { cfmakeraw(&t); t.c_cflag |= CLOCAL | CREAD; tcsetattr(f, TCSANOW, &t); }
		tcflush(f, TCIOFLUSH);
	}
	~UnixPort() { ::close(f); }
	size_t read(void *p, size_t n) override
	{
		pollfd q = {f, POLLIN, 0};
		int r = poll(&q, 1, 1000);
		if (r < 0 && errno == EINTR) return 0;
		if (r < 0 || (r && !(q.revents & POLLIN))) throw UsbError("read: the cable was unplugged");
		if (!r) return 0;
		ssize_t g = ::read(f, p, n);
		if (g < 0 && (errno == EAGAIN || errno == EINTR)) return 0;
		if (g <= 0) throw UsbError("read: the cable was unplugged");
		return g;
	}
	void write(const void *p, size_t n) override
	{
		for (const char *c = (const char *)p; n;) {
			ssize_t g = ::write(f, c, n);
			if (g > 0) { c += g; n -= g; continue; }
			if (g < 0 && errno != EAGAIN && errno != EINTR) throw UsbError(std::string("write: ") + strerror(errno));
			pollfd q = {f, POLLOUT, 0};
			if (!poll(&q, 1, 20000)) throw UsbError("write timed out");
		}
	}
};

std::unique_ptr<Port> Port::open(const std::string &name) { return std::make_unique<UnixPort>(name); }

std::vector<std::string> Port::find()
{
	std::vector<std::string> v;
	std::error_code e;
#ifdef __APPLE__
	const char *dir = "/dev", *start = "cu.usbmodem";
#else
	const char *dir = "/dev/serial/by-id", *start = "usb-";
#endif
	for (auto &x : std::filesystem::directory_iterator(dir, e)) {
		std::string n = x.path().filename().string(), l = n;
		std::transform(l.begin(), l.end(), l.begin(), [](unsigned char c) { return (char)tolower(c); });
		if (!l.compare(0, strlen(start), start) && (l.find("vitastream") != l.npos || l.find("vitacompanion") != l.npos || l.find("vcompusb") != l.npos)) v.push_back(x.path().string());
	}
	std::sort(v.begin(), v.end());
	return v;
}
