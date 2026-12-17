#define UNICODE
#define NOMINMAX
#include "usb.h"
#include <windows.h>

static std::string failure(const char *what) { char t[64]; snprintf(t, sizeof t, "%s: Windows error %lu", what, GetLastError()); return t; }

struct WinPort : Port {
	HANDLE h;
	explicit WinPort(const std::string &name)
	{
		h = CreateFileA(("\\\\.\\" + name).c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, 0, nullptr);
		if (h == INVALID_HANDLE_VALUE) throw UsbError(failure(name.c_str()));
		SetupComm(h, 1 << 18, 1 << 18);
		COMMTIMEOUTS t = {MAXDWORD, MAXDWORD, 1000, 0, 20000}; // reads return as soon as some data is there, or after one second
		SetCommTimeouts(h, &t);
		PurgeComm(h, 0xf);
	}
	~WinPort() { CloseHandle(h); }
	size_t read(void *p, size_t n) override
	{
		DWORD g = 0;
		if (!ReadFile(h, p, (DWORD)n, &g, nullptr)) throw UsbError(failure("read"));
		return g;
	}
	void write(const void *p, size_t n) override
	{
		for (const char *c = (const char *)p; n;) {
			DWORD g = 0;
			if (!WriteFile(h, c, (DWORD)n, &g, nullptr)) throw UsbError(failure("write"));
			if (!g) throw UsbError("write timed out");
			c += g; n -= g;
		}
	}
};

std::unique_ptr<Port> Port::open(const std::string &name) { return std::make_unique<WinPort>(name); }

std::vector<std::string> Port::find()
{
	std::vector<std::string> present, found;
	HKEY k;
	if (RegOpenKeyExA(HKEY_LOCAL_MACHINE, "HARDWARE\\DEVICEMAP\\SERIALCOMM", 0, KEY_READ, &k) == ERROR_SUCCESS) {
		char n[256], v[256];
		for (DWORD i = 0, a = sizeof n, b = sizeof v - 1; RegEnumValueA(k, i, n, &a, nullptr, nullptr, (BYTE *)v, &b) == ERROR_SUCCESS; i++, a = sizeof n, b = sizeof v - 1) { v[b] = 0; present.push_back(v); }
		RegCloseKey(k);
	}
	for (const char *d : {"PID_1337&MI_04", "PID_1338"}) { // with vitastream, vitacompanion alone
		std::string base = std::string("SYSTEM\\CurrentControlSet\\Enum\\USB\\VID_054C&") + d;
		if (RegOpenKeyExA(HKEY_LOCAL_MACHINE, base.c_str(), 0, KEY_READ, &k) != ERROR_SUCCESS) continue;
		char n[256];
		for (DWORD i = 0, a = sizeof n; RegEnumKeyExA(k, i, n, &a, nullptr, nullptr, nullptr, nullptr) == ERROR_SUCCESS; i++, a = sizeof n) {
			char v[64]; DWORD b = sizeof v;
			if (RegGetValueA(k, (std::string(n) + "\\Device Parameters").c_str(), "PortName", RRF_RT_REG_SZ, nullptr, v, &b) == ERROR_SUCCESS)
				for (auto &p : present) if (p == v) { found.push_back(p); break; }
		}
		RegCloseKey(k);
	}
	return found;
}
