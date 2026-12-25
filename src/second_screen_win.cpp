// Second Screen: a monitor of this PC shown on the Vita, over the USB cable (vitacompanion), and the Vita's touch screen
// as the mouse there. Starts the Vita app VSCR00001, which borrows the line from vitacompanion while it runs.
//   SecondScreen.exe [--monitor=N] [--quality=1..100] [--fps=N] [--list]
// Monitor: by default one with "960" or the smallest; the Vita shows 960x544 (a monitor of that size is shown 1:1).
#define UNICODE
#define NOMINMAX
#include "usb.h"
#include "vdd_win.h"
#include <windows.h>
#include <shellapi.h>
#include <d3d11.h>
#include <dxgi1_2.h>
#include <wincodec.h>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#pragma comment(lib, "d3d11.lib")
#pragma comment(lib, "dxgi.lib")
#pragma comment(lib, "windowscodecs.lib")
#pragma comment(lib, "ole32.lib")
#pragma comment(lib, "shell32.lib")
#pragma comment(lib, "advapi32.lib")
#pragma comment(lib, "user32.lib")

// the icon by the clock while it runs: its menu stops it, a balloon says why it stopped
static bool italian; // (--lang=it; English otherwise)
static const wchar_t *TR(const wchar_t *en, const wchar_t *it) { return italian ? it : en; }
struct Tray {
	HWND w = nullptr; NOTIFYICONDATAW nid = {};
	std::thread t; HANDLE stop = nullptr; HANDLE ready = nullptr;
	static LRESULT CALLBACK proc(HWND h, UINT m, WPARAM wp, LPARAM lp)
	{
		Tray *me = (Tray *)GetWindowLongPtrW(h, GWLP_USERDATA);
		static const UINT BAR = RegisterWindowMessageW(L"TaskbarCreated"); // (Explorer started again: the icon must be put back)
		if (m == BAR && me) { me->nid.uFlags = NIF_ICON | NIF_TIP | NIF_MESSAGE; Shell_NotifyIconW(NIM_ADD, &me->nid); return 0; }
		if (m == WM_APP + 1 && me && (LOWORD(lp) == WM_RBUTTONUP || LOWORD(lp) == WM_LBUTTONUP || LOWORD(lp) == WM_CONTEXTMENU)) {
			HMENU mn = CreatePopupMenu();
			AppendMenuW(mn, MF_STRING, 1, TR(L"Stop the second screen", L"Spegni il secondo schermo"));
			POINT p; GetCursorPos(&p);
			SetForegroundWindow(h);
			if (TrackPopupMenu(mn, TPM_RETURNCMD | TPM_RIGHTBUTTON, p.x, p.y, 0, h, nullptr) == 1) SetEvent(me->stop);
			DestroyMenu(mn);
			return 0;
		}
		if (m == WM_APP + 2) { PostQuitMessage(0); return 0; }
		return DefWindowProcW(h, m, wp, lp);
	}
	void start(HANDLE s)
	{
		stop = s; ready = CreateEventW(nullptr, TRUE, FALSE, nullptr);
		t = std::thread([this] {
			WNDCLASSW c = {}; c.lpfnWndProc = proc; c.hInstance = GetModuleHandleW(nullptr); c.lpszClassName = L"VitaSecondScreenTray";
			RegisterClassW(&c);
			w = CreateWindowW(c.lpszClassName, L"", 0, 0, 0, 0, 0, nullptr, nullptr, c.hInstance, nullptr);
			SetWindowLongPtrW(w, GWLP_USERDATA, (LONG_PTR)this);
			nid.cbSize = sizeof nid; nid.hWnd = w; nid.uID = 1; nid.uFlags = NIF_ICON | NIF_TIP | NIF_MESSAGE;
			nid.uCallbackMessage = WM_APP + 1;
			nid.hIcon = LoadIconW(GetModuleHandleW(nullptr), L"ICON");
			if (!nid.hIcon) nid.hIcon = LoadIconW(nullptr, IDI_APPLICATION);
			wcscpy_s(nid.szTip, TR(L"Vita Second Screen: starting", L"Vita Second Screen: si avvia"));
			Shell_NotifyIconW(NIM_ADD, &nid);
			SetEvent(ready);
			MSG m;
			while (GetMessageW(&m, nullptr, 0, 0) > 0) { TranslateMessage(&m); DispatchMessageW(&m); }
			Shell_NotifyIconW(NIM_DELETE, &nid);
			DestroyWindow(w);
		});
		WaitForSingleObject(ready, 3000);
	}
	void tip(const wchar_t *s) { if (!w) return; nid.uFlags = NIF_TIP; wcscpy_s(nid.szTip, s); Shell_NotifyIconW(NIM_MODIFY, &nid); }
	void balloon(const wchar_t *s)
	{
		if (!w) return;
		nid.uFlags = NIF_INFO; nid.dwInfoFlags = NIIF_WARNING;
		wcscpy_s(nid.szInfoTitle, L"Vita Second Screen"); wcscpy_s(nid.szInfo, s);
		Shell_NotifyIconW(NIM_MODIFY, &nid);
		Sleep(4000); // (it stays a moment before the icon goes)
	}
	~Tray() { if (w) PostMessageW(w, WM_APP + 2, 0, 0); if (t.joinable()) t.join(); }
};

static const uint32_t MAGIC_FRAME = 0x31435356u, MAGIC_STRIPS = 0x32435356u, MAGIC_INPUT = 0x31545356u;
static const int VW = 960, VH = 544;
#pragma pack(push, 1)
struct FrameHead { uint32_t magic, size; uint16_t w, h; uint32_t seq; };
struct InputMsg { uint32_t magic, buttons; uint16_t x, y; uint8_t down, frames_ok; uint16_t seq; };
#pragma pack(pop)
static_assert(sizeof(FrameHead) == 16 && sizeof(InputMsg) == 16, "sizes");

// the Vita's buttons (SceCtrlButtons)
enum { B_UP = 0x10, B_DOWN = 0x40, B_LT = 0x100, B_RT = 0x200, B_CROSS = 0x4000 };

template <class T> struct Com { T *p = nullptr; ~Com() { if (p) p->Release(); } T **operator&() { return &p; } T *operator->() { return p; } operator T *() { return p; } };

// ---- the serial line, overlapped: the reader thread and the picture writes at the same time
struct SerialLine {
	HANDLE h = INVALID_HANDLE_VALUE;
	bool open(const std::string &name)
	{
		h = CreateFileA(("\\\\.\\" + name).c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, FILE_FLAG_OVERLAPPED, nullptr);
		if (h == INVALID_HANDLE_VALUE) return false;
		SetupComm(h, 1 << 20, 1 << 20);
		COMMTIMEOUTS t = {MAXDWORD, MAXDWORD, 500, 0, 5000};
		SetCommTimeouts(h, &t);
		PurgeComm(h, 0xf);
		return true;
	}
	void close() { if (h != INVALID_HANDLE_VALUE) CloseHandle(h); h = INVALID_HANDLE_VALUE; }
	size_t read(void *p, size_t n)
	{
		OVERLAPPED o = {}; o.hEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
		DWORD g = 0;
		if (!ReadFile(h, p, (DWORD)n, &g, &o) && GetLastError() == ERROR_IO_PENDING) GetOverlappedResult(h, &o, &g, TRUE);
		CloseHandle(o.hEvent);
		return g;
	}
	bool write(const void *p, size_t n)
	{
		OVERLAPPED o = {}; o.hEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
		DWORD g = 0;
		BOOL ok = WriteFile(h, p, (DWORD)n, &g, &o);
		if (!ok && GetLastError() == ERROR_IO_PENDING) ok = GetOverlappedResult(h, &o, &g, TRUE);
		CloseHandle(o.hEvent);
		return ok && g == n;
	}
};

// ---- monitors
struct Mon { Com<IDXGIOutput1> out; Com<IDXGIAdapter1> ad; RECT r; std::wstring name, dev; };
static std::vector<Mon *> monitors()
{
	std::vector<Mon *> v;
	Com<IDXGIFactory1> f;
	if (FAILED(CreateDXGIFactory1(__uuidof(IDXGIFactory1), (void **)&f))) return v;
	for (UINT a = 0;; a++) {
		Com<IDXGIAdapter1> ad;
		if (f->EnumAdapters1(a, &ad) == DXGI_ERROR_NOT_FOUND) break;
		for (UINT o = 0;; o++) {
			Com<IDXGIOutput> out;
			if (ad->EnumOutputs(o, &out) == DXGI_ERROR_NOT_FOUND) break;
			DXGI_OUTPUT_DESC d; out->GetDesc(&d);
			Mon *m = new Mon;
			out->QueryInterface(__uuidof(IDXGIOutput1), (void **)&m->out);
			m->ad.p = ad.p; ad.p->AddRef();
			m->r = d.DesktopCoordinates; m->name = m->dev = d.DeviceName;
			MONITORINFOEXW mi = {}; mi.cbSize = sizeof mi;
			if (GetMonitorInfoW(d.Monitor, &mi)) m->name = mi.szDevice;
			DISPLAY_DEVICEW dd = {}; dd.cb = sizeof dd;
			if (EnumDisplayDevicesW(mi.szDevice, 0, &dd, 0)) m->name += std::wstring(L" ") + dd.DeviceString;
			v.push_back(m);
		}
	}
	return v;
}

// where a monitor is now and how large (it can be moved, or change size, while it is shown)
static bool where(const std::wstring &dev, RECT &r)
{
	DEVMODEW m = {}; m.dmSize = sizeof m;
	if (!EnumDisplaySettingsExW(dev.c_str(), ENUM_CURRENT_SETTINGS, &m, 0) || !m.dmPelsWidth || !m.dmPelsHeight) return false;
	r = {m.dmPosition.x, m.dmPosition.y, m.dmPosition.x + (LONG)m.dmPelsWidth, m.dmPosition.y + (LONG)m.dmPelsHeight};
	return true;
}

// ---- JPEG through Windows' own codec
struct Jpeg {
	Com<IWICImagingFactory> f;
	std::vector<uint8_t> packed;
	bool init() { return SUCCEEDED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&f))); }
	bool encode(const uint8_t *bgrx, int w, int h, float q, std::vector<uint8_t> &out)
	{
		Com<IStream> s;
		if (FAILED(CreateStreamOnHGlobal(nullptr, TRUE, &s))) return false;
		Com<IWICBitmapEncoder> e;
		if (FAILED(f->CreateEncoder(GUID_ContainerFormatJpeg, nullptr, &e)) || FAILED(e->Initialize(s, WICBitmapEncoderNoCache))) return false;
		Com<IWICBitmapFrameEncode> fr; Com<IPropertyBag2> bag;
		if (FAILED(e->CreateNewFrame(&fr, &bag))) return false;
		PROPBAG2 opt = {}; opt.pstrName = (LPOLESTR)L"ImageQuality";
		VARIANT val; VariantInit(&val); val.vt = VT_R4; val.fltVal = q;
		bag->Write(1, &opt, &val);
		PROPBAG2 sub = {}; sub.pstrName = (LPOLESTR)L"JpegYCrCbSubsampling"; // 4:2:0
		VARIANT sv; VariantInit(&sv); sv.vt = VT_UI1; sv.bVal = 1; // WICJpegYCrCbSubsampling420
		bag->Write(1, &sub, &sv);
		if (FAILED(fr->Initialize(bag)) || FAILED(fr->SetSize(w, h))) return false;
		WICPixelFormatGUID pf = GUID_WICPixelFormat32bppBGR;
		fr->SetPixelFormat(&pf);
		// the JPEG encoder takes 24 bits a pixel (it says so by changing pf): packed to 3 bytes
		const BYTE *px = bgrx; UINT stride = w * 4;
		if (pf == GUID_WICPixelFormat24bppBGR) {
			packed.resize((size_t)w * h * 3);
			for (size_t i = 0, n = (size_t)w * h; i < n; i++) memcpy(&packed[i * 3], bgrx + i * 4, 3);
			px = packed.data(); stride = w * 3;
		} else if (pf != GUID_WICPixelFormat32bppBGR) return false;
		if (FAILED(fr->WritePixels(h, stride, stride * h, (BYTE *)px)) || FAILED(fr->Commit()) || FAILED(e->Commit())) return false;
		HGLOBAL g; GetHGlobalFromStream(s, &g);
		STATSTG st; s->Stat(&st, STATFLAG_NONAME);
		out.resize((size_t)st.cbSize.QuadPart);
		void *p = GlobalLock(g); memcpy(out.data(), p, out.size()); GlobalUnlock(g);
		return true;
	}
};

// area average of the monitor's picture into w x h (a monitor of exactly that size: copied 1:1)
static void shrink(const uint8_t *src, int sw, int sh, int pitch, uint8_t *dst, int w, int h)
{
	for (int y = 0; y < h; y++) {
		const int y0 = y * sh / h, y1 = std::max(y0 + 1, (y + 1) * sh / h);
		for (int x = 0; x < w; x++) {
			const int x0 = x * sw / w, x1 = std::max(x0 + 1, (x + 1) * sw / w);
			unsigned b = 0, g = 0, r = 0, n = 0;
			for (int yy = y0; yy < y1; yy += 1 + (y1 - y0 > 2))
				for (int xx = x0; xx < x1; xx += 1 + (x1 - x0 > 2)) {
					const uint8_t *p = src + yy * pitch + xx * 4;
					b += p[0]; g += p[1]; r += p[2]; n++;
				}
			uint8_t *d = dst + (y * w + x) * 4;
			d[0] = (uint8_t)(b / n); d[1] = (uint8_t)(g / n); d[2] = (uint8_t)(r / n); d[3] = 255;
		}
	}
}

// the mouse pointer (the desktop copy leaves it out): a small arrow, black edge, white inside
static void draw_pointer(uint8_t *img, int w, int h, int px, int py)
{
	static const char *A[] = {"X", "XX", "X.X", "X..X", "X...X", "X....X", "X.....X", "X......X", "X.......X", "X....XXXX", "X..X.X", "X.X X.X", "XX  X.X", "X    XX"};
	for (int r = 0; r < 14; r++)
		for (int c = 0; A[r][c]; c++) {
			const int x = px + c, y = py + r;
			if (A[r][c] == ' ' || x < 0 || y < 0 || x >= w || y >= h) continue;
			uint8_t *d = img + (y * w + x) * 4;
			const uint8_t v = A[r][c] == 'X' ? 0 : 255;
			d[0] = d[1] = d[2] = v;
		}
}

static void mouse(const RECT &mr, int mx, int my, DWORD flags, int wheel = 0)
{
	const int vx = GetSystemMetrics(SM_XVIRTUALSCREEN), vy = GetSystemMetrics(SM_YVIRTUALSCREEN);
	const int vw = GetSystemMetrics(SM_CXVIRTUALSCREEN), vh = GetSystemMetrics(SM_CYVIRTUALSCREEN);
	INPUT in = {}; in.type = INPUT_MOUSE;
	in.mi.dx = (LONG)std::lround((mr.left + mx - vx) * 65535.0 / (vw - 1));
	in.mi.dy = (LONG)std::lround((mr.top + my - vy) * 65535.0 / (vh - 1));
	in.mi.mouseData = (DWORD)wheel;
	in.mi.dwFlags = flags | MOUSEEVENTF_MOVE | MOUSEEVENTF_ABSOLUTE | MOUSEEVENTF_VIRTUALDESK;
	SendInput(1, &in, sizeof in);
}

int main(int argc, char **argv)
{
	// started from the Start menu there is nowhere to write: the lines go to %ProgramData%\VitaSecondScreen\log.txt
	{
		HANDLE o = GetStdHandle(STD_OUTPUT_HANDLE);
		if (!o || o == INVALID_HANDLE_VALUE || GetFileType(o) == FILE_TYPE_UNKNOWN) {
			char d[MAX_PATH];
			if (GetEnvironmentVariableA("ProgramData", d, MAX_PATH)) {
				std::string dir = std::string(d) + "\\VitaSecondScreen";
				CreateDirectoryA(dir.c_str(), nullptr);
				freopen((dir + "\\log.txt").c_str(), "w", stdout);
			}
		}
	}
	setvbuf(stdout, nullptr, _IONBF, 0); // (the lines show up at once, also in a log)
	// one at a time, and a switch: started again (or with --stop) it stops the one running, which gives the virtual
	// monitor back; the Vita's START+SELECT stops it too
	HANDLE stop = CreateEventW(nullptr, TRUE, FALSE, L"VitaSecondScreenStop");
	const bool other = GetLastError() == ERROR_ALREADY_EXISTS;
	bool stop_it = false, look_only = false;
	for (int i = 1; i < argc; i++) {
		const std::string a = argv[i];
		stop_it |= a == "--stop";
		if (a == "--lang=it") italian = true;
		look_only |= a == "--list" || a == "--paths" || a == "--leave" || a == "--join";
	}
	if (stop_it || (other && !look_only)) { SetEvent(stop); return 0; }
	if (!other) ResetEvent(stop);
	static Tray tray; // (static: it goes last, after the virtual monitor is given back)
	if (!look_only) tray.start(stop);
	SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
	CoInitializeEx(nullptr, COINIT_MULTITHREADED);
	int want = -1, quality = 80, fps = 60, strips = 3;
	bool list = false;
	for (int i = 1; i < argc; i++) {
		std::string a = argv[i];
		if (a.rfind("--monitor=", 0) == 0) want = atoi(a.c_str() + 10);
		else if (a.rfind("--quality=", 0) == 0) quality = std::clamp(atoi(a.c_str() + 10), 10, 100);
		else if (a.rfind("--fps=", 0) == 0) fps = std::clamp(atoi(a.c_str() + 6), 1, 60);
		else if (a.rfind("--strips=", 0) == 0) strips = std::clamp(atoi(a.c_str() + 9), 1, 4);
		else if (a == "--list") list = true;
		else if (a == "--paths") { // the display paths with their targets (to see what the virtual monitor is called)
			std::vector<DISPLAYCONFIG_PATH_INFO> ps; std::vector<DISPLAYCONFIG_MODE_INFO> ms;
			if (vdd::query(QDC_ALL_PATHS, ps, ms))
				for (auto &p : ps) {
					DISPLAYCONFIG_TARGET_DEVICE_NAME t = {}; t.header.type = DISPLAYCONFIG_DEVICE_INFO_GET_TARGET_NAME; t.header.size = sizeof t;
					t.header.adapterId = p.targetInfo.adapterId; t.header.id = p.targetInfo.id;
					if (DisplayConfigGetDeviceInfo(&t.header) == ERROR_SUCCESS && p.targetInfo.targetAvailable)
						wprintf(L"%ls %ls  %ls\n", (p.flags & DISPLAYCONFIG_PATH_ACTIVE) ? L"on " : L"off", t.monitorFriendlyDeviceName, t.monitorDevicePath);
				}
			wprintf(L"virtual monitor: %d\n", vdd::state());
			return 0;
		}
		else if (a == "--leave") return vdd::leave() ? 0 : 1;
		else if (a == "--join") return vdd::join() ? 0 : 1;
	}
	// the virtual monitor (when installed) joins the desktop while the Vita shows it, and leaves it at the end
	struct Joined { bool on = false; ~Joined() { if (on) vdd::leave(); } } joined;
	if (want < 0 && !list && vdd::state() == 0 && vdd::join()) {
		joined.on = true;
		for (int i = 0; i < 30 && vdd::state() != 1; i++) std::this_thread::sleep_for(std::chrono::milliseconds(100));
		std::this_thread::sleep_for(std::chrono::milliseconds(500)); // (the desktop copy of a new screen takes a moment)
	}
	auto mons = monitors();
	for (size_t i = 0; i < mons.size(); i++) {
		const RECT &r = mons[i]->r;
		wprintf(L"monitor %zu: %ldx%ld at %ld,%ld  %ls\n", i, r.right - r.left, r.bottom - r.top, r.left, r.top, mons[i]->name.c_str());
	}
	if (list || mons.empty()) return 0;
	if (want < 0 || want >= (int)mons.size()) { // the smallest monitor (a virtual 960x544 one, when there is one)
		want = 0;
		for (size_t i = 1; i < mons.size(); i++) {
			const RECT &a = mons[i]->r, &b = mons[want]->r;
			if ((a.right - a.left) * (a.bottom - a.top) < (b.right - b.left) * (b.bottom - b.top)) want = (int)i;
		}
	}
	Mon *M = mons[want];
	struct Shape { // the monitor and its picture on the Vita
		RECT r; int MW, MH, OW, OH;
		explicit Shape(const RECT &a) : r(a), MW(a.right - a.left), MH(a.bottom - a.top)
		{
			const double s = std::min((double)VW / MW, (double)VH / MH);
			OW = std::max(2, std::min(VW, (int)std::lround(MW * s)) & ~1); OH = std::max(2, std::min(VH, (int)std::lround(MH * s)) & ~1);
		}
	};
	Shape now_shown(M->r);
	std::mutex shape_lock; // (the reader's thread turns touches into places on the monitor)
	auto shape = [&] { std::lock_guard<std::mutex> l(shape_lock); return now_shown; };
	wprintf(L"showing monitor %d (%dx%d) as %dx%d on the Vita\n", want, now_shown.MW, now_shown.MH, now_shown.OW, now_shown.OH);

	// the Vita app (already open: it holds the line and vitacompanion is busy), then the line for the pictures
	SerialLine line;
	std::atomic<bool> run{true}, alive{false};
	std::atomic<int> shown{0};
	auto look = [&](int tries) {
		for (int t = 0; t < tries && !alive; t++) {
			for (auto &name : Port::find()) {
				if (!line.open(name)) { printf("%s: busy\n", name.c_str()); continue; }
				// (a read gives what has come so far, maybe part of a message: the magic is looked for in what piles up)
				std::vector<uint8_t> got;
				const auto until = std::chrono::steady_clock::now() + std::chrono::milliseconds(1500);
				while (!alive && std::chrono::steady_clock::now() < until) {
					uint8_t b[256];
					const size_t g = line.read(b, sizeof b);
					got.insert(got.end(), b, b + g);
					for (size_t i = 0; i + 4 <= got.size() && !alive; i++)
						if (!memcmp(&got[i], &MAGIC_INPUT, 4)) alive = true;
				}
				if (alive) { printf("Vita app on %s\n", name.c_str()); break; }
				line.close();
			}
			if (!alive && t + 1 < tries) std::this_thread::sleep_for(std::chrono::milliseconds(500));
		}
	};
	look(1);
	if (!alive) {
		// (a viewer may have darkened the Vita's panel: here it is the screen)
		// (the app may take the line before vitacompanion answers the launch: then it is looked for all the same)
		bool sent = false;
		try { Vita v; v.command("panel on"); sent = true; printf("launch: %s\n", v.command("launch VSCR00001").c_str()); }
		catch (std::exception &e) {
			printf("vitacompanion: %s\n", e.what());
			if (!sent) { tray.balloon(TR(L"The Vita does not answer: is it on the cable, with vitacompanion?", L"La Vita non risponde: è sul cavo, con vitacompanion attivo?")); return 1; }
		}
		std::this_thread::sleep_for(std::chrono::seconds(2));
		look(20);
	}
	if (!alive) {
		printf("the Vita app did not answer\n");
		tray.balloon(TR(L"The Second Screen app on the Vita did not answer. Close a Vita viewer, if one is open, and try again.",
		                L"L'app Second Screen sulla Vita non ha risposto. Chiudi il visore della Vita, se è aperto, e riprova."));
		return 1;
	}
	tray.tip(TR(L"Vita Second Screen: on (click to stop it)", L"Vita Second Screen: acceso (clic per spegnerlo)"));

	// touch and buttons -> mouse on that monitor
	std::thread reader([&] {
		InputMsg m, last = {};
		uint8_t buf[256]; size_t have = 0;
		auto quiet = std::chrono::steady_clock::now();
		while (run) {
			size_t g = line.read(buf + have, sizeof buf - have);
			if (!g) {
				if (std::chrono::steady_clock::now() - quiet > std::chrono::seconds(4)) { printf("the Vita app is gone\n"); run = false; }
				continue;
			}
			quiet = std::chrono::steady_clock::now();
			have += g;
			size_t at = 0;
			while (have - at >= sizeof m) {
				memcpy(&m, buf + at, sizeof m);
				if (m.magic != MAGIC_INPUT) { at++; continue; }
				at += sizeof m;
				shown = m.frames_ok;
				const Shape S = shape();
				// touch 1920x1088 -> the picture on the Vita -> the monitor
				const double tx = m.x / 2.0 - (VW - S.OW) / 2.0, ty = m.y / 2.0 - (VH - S.OH) / 2.0;
				const int mx = std::clamp((int)std::lround(tx * S.MW / S.OW), 0, S.MW - 1), my = std::clamp((int)std::lround(ty * S.MH / S.OH), 0, S.MH - 1);
				if (m.down && !last.down) mouse(S.r, mx, my, MOUSEEVENTF_LEFTDOWN);
				else if (m.down) mouse(S.r, mx, my, 0);
				else if (last.down) { POINT p; GetCursorPos(&p); mouse(S.r, p.x - S.r.left, p.y - S.r.top, MOUSEEVENTF_LEFTUP); }
				const uint32_t press = m.buttons & ~last.buttons, rel = ~m.buttons & last.buttons;
				POINT p; GetCursorPos(&p);
				const int cx = p.x - S.r.left, cy = p.y - S.r.top;
				if (press & B_RT) mouse(S.r, cx, cy, MOUSEEVENTF_RIGHTDOWN);
				if (rel & B_RT) mouse(S.r, cx, cy, MOUSEEVENTF_RIGHTUP);
				if (press & B_CROSS) mouse(S.r, cx, cy, MOUSEEVENTF_LEFTDOWN);
				if (rel & B_CROSS) mouse(S.r, cx, cy, MOUSEEVENTF_LEFTUP);
				if (m.buttons & B_UP) mouse(S.r, cx, cy, MOUSEEVENTF_WHEEL, WHEEL_DELTA / 2);
				if (m.buttons & B_DOWN) mouse(S.r, cx, cy, MOUSEEVENTF_WHEEL, -WHEEL_DELTA / 2);
				last = m;
			}
			memmove(buf, buf + at, have - at); have -= at;
		}
		// a button still held when the Vita goes would stay down on the PC
		POINT p; GetCursorPos(&p);
		const RECT r = shape().r;
		if (last.down || (last.buttons & B_CROSS)) mouse(r, p.x - r.left, p.y - r.top, MOUSEEVENTF_LEFTUP);
		if (last.buttons & B_RT) mouse(r, p.x - r.left, p.y - r.top, MOUSEEVENTF_RIGHTUP);
	});

	// the monitor's pictures
	Com<ID3D11Device> dev; Com<ID3D11DeviceContext> ctx;
	auto drop = [](auto &c) { if (c.p) c.p->Release(); c.p = nullptr; };
	D3D11CreateDevice(M->ad, D3D_DRIVER_TYPE_UNKNOWN, nullptr, 0, nullptr, 0, D3D11_SDK_VERSION, &dev, nullptr, &ctx);
	Com<IDXGIOutputDuplication> dup;
	Com<ID3D11Texture2D> stage;
	Jpeg jpeg; jpeg.init();
	int OW = now_shown.OW, OH = now_shown.OH;
	std::vector<uint8_t> pic(OW * OH * 4), out, msg;
	uint32_t seq = 0;
	auto last_sent = std::chrono::steady_clock::now() - std::chrono::seconds(5), last_try = last_sent, last_look = last_sent;
	bool fresh = true;
	int misses = 0;
	unsigned sent = 0, bytes = 0; auto tick = std::chrono::steady_clock::now();
	while (run) {
		if (WaitForSingleObject(stop, 0) == WAIT_OBJECT_0) { printf("stopped\n"); break; }
		if (std::chrono::steady_clock::now() - last_look > std::chrono::seconds(1)) { // the monitor moved, or has another size
			last_look = std::chrono::steady_clock::now();
			RECT r;
			if (where(M->dev, r) && !EqualRect(&r, &now_shown.r)) {
				{ std::lock_guard<std::mutex> l(shape_lock); now_shown = Shape(r); }
				printf("the monitor is now %dx%d at %ld,%ld\n", now_shown.MW, now_shown.MH, r.left, r.top);
				if (now_shown.OW != OW || now_shown.OH != OH) { OW = now_shown.OW; OH = now_shown.OH; pic.assign((size_t)OW * OH * 4, 0); }
			}
		}
		// While the PC is locked, or asks for an administrator, Windows gives no pictures. The last one goes on being sent:
		// the Vita's app closes after 5 seconds with nothing.
		if (!dup && std::chrono::steady_clock::now() - last_try > std::chrono::milliseconds(500)) {
			last_try = std::chrono::steady_clock::now();
			if (dev && FAILED(dev->GetDeviceRemovedReason())) { printf("the graphics card restarted\n"); drop(stage); drop(ctx); drop(dev); }
			if (!dev) D3D11CreateDevice(M->ad, D3D_DRIVER_TYPE_UNKNOWN, nullptr, 0, nullptr, 0, D3D11_SDK_VERSION, &dev, nullptr, &ctx);
			if (dev && SUCCEEDED(M->out->DuplicateOutput(dev, &dup))) misses = 0;
			else if (++misses % 6 == 0) // (after a change of screens or of driver the old handles can be good for nothing)
				for (Mon *m : monitors())
					if (m->dev == M->dev) { M = m; drop(stage); drop(ctx); drop(dev); break; }
		}
		DXGI_OUTDUPL_FRAME_INFO fi; Com<IDXGIResource> res;
		HRESULT hr = DXGI_ERROR_WAIT_TIMEOUT;
		if (dup) hr = dup->AcquireNextFrame(1000 / fps, &fi, &res);
		else std::this_thread::sleep_for(std::chrono::milliseconds(50));
		if (FAILED(hr) && hr != DXGI_ERROR_WAIT_TIMEOUT) { printf("no pictures from Windows: %08lx\n", (unsigned long)hr); drop(dup); }
		if (SUCCEEDED(hr)) {
			Com<ID3D11Texture2D> tex; res->QueryInterface(__uuidof(ID3D11Texture2D), (void **)&tex);
			D3D11_TEXTURE2D_DESC d, had = {}; tex->GetDesc(&d);
			if (stage) stage->GetDesc(&had);
			if (had.Width != d.Width || had.Height != d.Height || had.Format != d.Format) {
				drop(stage);
				d.Usage = D3D11_USAGE_STAGING; d.BindFlags = 0; d.CPUAccessFlags = D3D11_CPU_ACCESS_READ; d.MiscFlags = 0;
				dev->CreateTexture2D(&d, nullptr, &stage);
			}
			if (stage) ctx->CopyResource(stage, tex);
			dup->ReleaseFrame();
			D3D11_MAPPED_SUBRESOURCE mp;
			if (stage && SUCCEEDED(ctx->Map(stage, 0, D3D11_MAP_READ, 0, &mp))) {
				shrink((const uint8_t *)mp.pData, (int)d.Width, (int)d.Height, mp.RowPitch, pic.data(), OW, OH);
				ctx->Unmap(stage, 0);
				fresh = true;
			}
		}
		const auto now = std::chrono::steady_clock::now();
		if (!fresh && now - last_sent < std::chrono::milliseconds(500)) continue; // (unchanged: once in a while anyway)
		if (now - last_sent < std::chrono::milliseconds(1000 / fps)) continue;
		std::vector<uint8_t> img = pic;
		const Shape &S = now_shown;
		CURSORINFO ci = {}; ci.cbSize = sizeof ci;
		if (GetCursorInfo(&ci) && (ci.flags & CURSOR_SHOWING) && PtInRect(&S.r, ci.ptScreenPos))
			draw_pointer(img.data(), OW, OH, (ci.ptScreenPos.x - S.r.left) * OW / S.MW, (ci.ptScreenPos.y - S.r.top) * OH / S.MH);
		// horizontal strips, each its own JPEG: the Vita decodes them on its cores at the same time
		// (heights a multiple of 16, the JPEG blocks; the last one takes the rest)
		std::vector<std::vector<uint8_t>> parts(strips);
		bool good = true;
		for (int k = 0, y = 0; k < strips && good; k++) {
			const int sh = k + 1 < strips ? (OH / strips) & ~15 : OH - y;
			good = jpeg.encode(img.data() + (size_t)y * OW * 4, OW, sh, quality / 100.0f, parts[k]);
			y += sh;
		}
		if (!good) continue;
		uint32_t total = 4 + 4 * strips;
		for (auto &p : parts) total += (uint32_t)p.size();
		FrameHead fh = {MAGIC_STRIPS, total, (uint16_t)OW, (uint16_t)OH, seq++};
		msg.resize(sizeof fh);
		memcpy(msg.data(), &fh, sizeof fh);
		const uint32_t n = strips;
		msg.insert(msg.end(), (const uint8_t *)&n, (const uint8_t *)&n + 4);
		for (auto &p : parts) { const uint32_t l = (uint32_t)p.size(); msg.insert(msg.end(), (const uint8_t *)&l, (const uint8_t *)&l + 4); }
		for (auto &p : parts) msg.insert(msg.end(), p.begin(), p.end());
		if (msg.size() % 512 == 0) msg.push_back(0); // (ends with a short packet)
		if (!line.write(msg.data(), msg.size())) { printf("write failed\n"); std::this_thread::sleep_for(std::chrono::milliseconds(200)); }
		last_sent = now; fresh = false;
		sent++; bytes += (unsigned)msg.size();
		if (now - tick > std::chrono::seconds(5)) {
			printf("%.1f pictures/s, %.0f KB each, Vita shown %d\n", sent / 5.0, bytes / 1024.0 / std::max(1u, sent), (int)shown);
			sent = bytes = 0; tick = now;
		}
	}
	const bool gone = run == false;
	run = false;
	reader.join();
	line.close();
	if (gone) tray.balloon(TR(L"The Vita stopped answering (app closed or cable out): second screen off.", L"La Vita non risponde più (app chiusa o cavo staccato): secondo schermo spento."));
	return 0;
}
