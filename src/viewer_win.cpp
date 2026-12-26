// The Vita's screen on Windows: Direct3D 11, drawn the moment a picture arrives, with RTX Video Super Resolution and RTX Video HDR.
#define UNICODE
#define NOMINMAX
#include "viewer.h"
#include "place.h"
#include <SDL3/SDL_log.h>
#include <SDL3/SDL_timer.h>
#include <windows.h>
#include <windowsx.h>
#include <avrt.h>
#include <d3d11_4.h>
#include <dwmapi.h>
#include <dxgi1_6.h>
#include <emmintrin.h>
#include <wrl/client.h>
#include <algorithm>
#include <cmath>
#include <memory>
#include <thread>
#pragma comment(lib, "d3d11")
#pragma comment(lib, "dxgi")
#pragma comment(lib, "avrt")
#pragma comment(lib, "user32")
#pragma comment(lib, "gdi32")
using Microsoft::WRL::ComPtr;
#define CK(x) do { HRESULT _h = (x); if (FAILED(_h)) { SDL_Log("%s -> %08lx", #x, _h); return false; } } while (0)
static LONGLONG now() { LARGE_INTEGER t; QueryPerformanceCounter(&t); return t.QuadPart; }

struct Video {
	HWND win;
	int W, H;         // the picture as it comes
	int SW = 0, SH = 0; // as it is drawn (a PSP picture at its real size)
	bool rtx, vsync;
	Halver halver;
	std::unique_ptr<Shrinker> shrinker;
	Enlarger enlarger;
	bool enlarged = false; // (the texture then holds the emulators' rectangle alone)
	Mark mark; // (the emulators' rectangle, or none)
	ComPtr<ID3D11Device> dev; ComPtr<ID3D11DeviceContext> ctx; ComPtr<ID3D11VideoDevice> vdev; ComPtr<ID3D11VideoContext1> vctx; ComPtr<IDXGIFactory6> fac;
	ComPtr<IDXGISwapChain3> sc; ComPtr<ID3D11VideoProcessorEnumerator> en; ComPtr<ID3D11VideoProcessor> vp; ComPtr<ID3D11Texture2D> tex, up; ComPtr<ID3D11VideoProcessorInputView> iv;
	UINT cw = 0, ch = 0;
	bool hdr = false;
	static const UINT FLAGS = DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING;
	HMONITOR mon = nullptr;
	LONGLONG lastP = 0;

	~Video() // (a window takes a new swap chain only once the old one is really gone)
	{
		if (!ctx) return;
		ctx->ClearState();
		iv.Reset(); vp.Reset(); en.Reset(); sc.Reset();
		ctx->Flush();
	}
	bool device()
	{
		CK(CreateDXGIFactory2(0, IID_PPV_ARGS(&fac)));
		ComPtr<IDXGIAdapter1> a;
		bool card = false;
		for (UINT i = 0; fac->EnumAdapterByGpuPreference(i, DXGI_GPU_PREFERENCE_HIGH_PERFORMANCE, IID_PPV_ARGS(&a)) == S_OK; i++) {
			DXGI_ADAPTER_DESC1 d;
			a->GetDesc1(&d);
			if (d.VendorId == 0x10de) { card = wcsstr(d.Description, L"RTX") != nullptr; break; }
			a.Reset();
		}
		rtx = rtx && card;
		CK(D3D11CreateDevice(a.Get(), a ? D3D_DRIVER_TYPE_UNKNOWN : D3D_DRIVER_TYPE_HARDWARE, nullptr, D3D11_CREATE_DEVICE_VIDEO_SUPPORT | D3D11_CREATE_DEVICE_BGRA_SUPPORT, nullptr, 0, D3D11_SDK_VERSION, &dev, nullptr, &ctx));
		CK(dev.As(&vdev));
		ComPtr<ID3D11VideoContext> v;
		CK(ctx.As(&v));
		CK(v.As(&vctx));
		ComPtr<IDXGIDevice1> dd;
		CK(dev.As(&dd));
		dd->SetMaximumFrameLatency(1);
		dd->SetGPUThreadPriority(7);
		return source(W, H);
	}
	bool source(int w, int h)
	{
		SW = w; SH = h;
		tex.Reset(); up.Reset();
		D3D11_TEXTURE2D_DESC t = {};
		t.Width = SW; t.Height = SH; t.MipLevels = t.ArraySize = 1; t.Format = DXGI_FORMAT_NV12; t.SampleDesc.Count = 1; t.BindFlags = D3D11_BIND_DECODER;
		CK(dev->CreateTexture2D(&t, nullptr, &tex));
		t.BindFlags = 0; t.Usage = D3D11_USAGE_STAGING; t.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
		CK(dev->CreateTexture2D(&t, nullptr, &up));
		return true;
	}
	bool screen_hdr()
	{
		ComPtr<IDXGIFactory1> f;
		if (FAILED(CreateDXGIFactory1(IID_PPV_ARGS(&f)))) return false;
		ComPtr<IDXGIAdapter1> a;
		for (UINT i = 0; f->EnumAdapters1(i, &a) == S_OK; i++) {
			ComPtr<IDXGIOutput> o;
			for (UINT j = 0; a->EnumOutputs(j, &o) == S_OK; j++) {
				ComPtr<IDXGIOutput6> o6;
				DXGI_OUTPUT_DESC1 d;
				if (SUCCEEDED(o.As(&o6)) && SUCCEEDED(o6->GetDesc1(&d)) && d.Monitor == mon) return d.ColorSpace == DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020;
			}
		}
		return false;
	}
	bool size() // (again when the window changes size or screen)
	{
		RECT r;
		GetClientRect(win, &r);
		cw = std::max(1L, r.right); ch = std::max(1L, r.bottom);
		mon = MonitorFromWindow(win, MONITOR_DEFAULTTONEAREST);
		hdr = rtx && screen_hdr();
		DXGI_FORMAT f = hdr ? DXGI_FORMAT_R10G10B10A2_UNORM : DXGI_FORMAT_B8G8R8A8_UNORM;
		if (!sc) {
			DXGI_SWAP_CHAIN_DESC1 d = {};
			d.Width = cw; d.Height = ch; d.Format = f; d.SampleDesc.Count = 1; d.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT; d.BufferCount = 4; d.Scaling = DXGI_SCALING_NONE; d.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD; d.Flags = FLAGS;
			ComPtr<IDXGISwapChain1> s;
			CK(fac->CreateSwapChainForHwnd(dev.Get(), win, &d, nullptr, nullptr, &s));
			CK(s.As(&sc));
			fac->MakeWindowAssociation(win, DXGI_MWA_NO_ALT_ENTER);
		} else {
			DXGI_SWAP_CHAIN_DESC1 o;
			CK(sc->GetDesc1(&o));
			if (o.Width != cw || o.Height != ch || o.Format != f) { ctx->ClearState(); CK(sc->ResizeBuffers(4, cw, ch, f, FLAGS)); }
		}
		const DXGI_COLOR_SPACE_TYPE out = hdr ? DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020 : DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709;
		sc->SetColorSpace1(out);
		D3D11_VIDEO_PROCESSOR_CONTENT_DESC c = {D3D11_VIDEO_FRAME_FORMAT_PROGRESSIVE, {60, 1}, (UINT)SW, (UINT)SH, {60, 1}, cw, ch, D3D11_VIDEO_USAGE_PLAYBACK_NORMAL};
		vp.Reset(); en.Reset(); iv.Reset();
		CK(vdev->CreateVideoProcessorEnumerator(&c, &en));
		CK(vdev->CreateVideoProcessor(en.Get(), 0, &vp));
		D3D11_VIDEO_PROCESSOR_INPUT_VIEW_DESC i = {};
		i.ViewDimension = D3D11_VPIV_DIMENSION_TEXTURE2D;
		CK(vdev->CreateVideoProcessorInputView(tex.Get(), en.Get(), &i, &iv));
		vctx->VideoProcessorSetStreamFrameFormat(vp.Get(), 0, D3D11_VIDEO_FRAME_FORMAT_PROGRESSIVE);
		vctx->VideoProcessorSetStreamAutoProcessingMode(vp.Get(), 0, FALSE);
		vctx->VideoProcessorSetStreamColorSpace1(vp.Get(), 0, DXGI_COLOR_SPACE_YCBCR_STUDIO_G22_LEFT_P709);
		vctx->VideoProcessorSetOutputColorSpace1(vp.Get(), out);
		D3D11_VIDEO_COLOR black = {};
		black.RGBA.A = 1;
		vctx->VideoProcessorSetOutputBackgroundColor(vp.Get(), FALSE, &black);
		const RECT src = mark.on() && !enlarged ? RECT{mark.x, mark.y, mark.x + mark.w, mark.y + mark.h} : RECT{0, 0, SW, SH};
		const double ph = src.bottom - src.top, pw = mark.on() ? ph * mark.shape() : ph * W / H; // (drawn with the shape it is meant to have)
		double s = std::min(cw / pw, ch / ph);
		LONG w = std::lround(pw * s), h = std::lround(ph * s), x = ((LONG)cw - w) / 2, y = ((LONG)ch - h) / 2;
		RECT dst = {x, y, x + w, y + h}, all = {0, 0, (LONG)cw, (LONG)ch};
		vctx->VideoProcessorSetStreamSourceRect(vp.Get(), 0, TRUE, &src);
		vctx->VideoProcessorSetStreamDestRect(vp.Get(), 0, TRUE, &dst);
		vctx->VideoProcessorSetOutputTargetRect(vp.Get(), TRUE, &all);
		static const GUID PPE = {0xd43ce1b3, 0x1f4b, 0x48ac, {0xba, 0xee, 0xc3, 0xc2, 0x53, 0x75, 0xe6, 0xf7}}, THDR = {0xfdd62bb4, 0x620b, 0x4fd7, {0x9a, 0xb3, 0x1e, 0x59, 0xd0, 0xd5, 0x44, 0xb3}};
		struct { UINT v, m, on; } a = {1, 2, rtx && s > 1.0};
		HRESULT h1 = vctx->VideoProcessorSetStreamExtension(vp.Get(), 0, &PPE, sizeof a, &a), h2 = S_FALSE;
		UINT can = 0;
		if (hdr) {
			vctx->VideoProcessorGetStreamExtension(vp.Get(), 0, &THDR, sizeof can, &can);
			struct { UINT v, m, on : 1, res : 31; } b = {4, 3, 1, 0};
			h2 = vctx->VideoProcessorSetStreamExtension(vp.Get(), 0, &THDR, sizeof b, &b);
		}
		SDL_Log("window %ux%u, picture %dx%d%s%s, super resolution %s, HDR screen %s, RTX HDR %s", cw, ch, SW, SH, mark.on() ? " (the emulator's rectangle)" : "", enlarged ? " (enlarged first: too small for super resolution)" : "", a.on && SUCCEEDED(h1) ? "on" : "off", hdr ? "yes" : "no", h2 == S_OK && can ? "on" : "off");
		return true;
	}
	// The Vita sends full range with the BT.601 matrix (as JPEG does); super resolution and RTX HDR are made for video, 16-235 with BT.709: without this blacks are crushed and whites burnt.
	static void studio(BYTE *d, size_t pitch, const BYTE *p, int SW, int SH)
	{
		static const __m128i z = _mm_setzero_si128(), h = _mm_set1_epi16(128), lo = _mm_set1_epi16(0xff), yk = _mm_set1_epi16(28142), y0 = _mm_set1_epi16(16 * 32 + 16); // 219/255 * 2^15
		auto q = [](double v) { return _mm_set1_epi16((short)std::lround(v * 32768)); };
		static const __m128i yu = q(-.11819 * 219 / 255), yv = q(-.21268 * 219 / 255), uu = q(1.01864 * 224 / 255), uv = q(.11461 * 224 / 255), vu = q(.07505 * 224 / 255), vv = q(1.02532 * 224 / 255), c0 = _mm_set1_epi16(128 * 32 + 16);
		auto mul = [](__m128i a, __m128i k) { return _mm_mulhi_epi16(_mm_slli_epi16(a, 6), k); }; // a * k in 1/32
		const BYTE *c = p + (size_t)SW * SH;
		BYTE *e = d + pitch * SH;
		for (int y = 0; y < SH; y += 2) for (int x = 0; x + 16 <= SW; x += 16) {
			__m128i w = _mm_loadu_si128((const __m128i *)(c + (size_t)(y / 2) * SW + x)), u = _mm_sub_epi16(_mm_and_si128(w, lo), h), v = _mm_sub_epi16(_mm_srli_epi16(w, 8), h);
			__m128i un = _mm_srai_epi16(_mm_add_epi16(_mm_add_epi16(mul(u, uu), mul(v, uv)), c0), 5), vn = _mm_srai_epi16(_mm_add_epi16(_mm_add_epi16(mul(u, vu), mul(v, vv)), c0), 5);
			_mm_storeu_si128((__m128i *)(e + (size_t)(y / 2) * pitch + x), _mm_packus_epi16(_mm_unpacklo_epi16(un, vn), _mm_unpackhi_epi16(un, vn)));
			__m128i t = _mm_add_epi16(_mm_add_epi16(mul(u, yu), mul(v, yv)), y0), tl = _mm_unpacklo_epi16(t, t), th = _mm_unpackhi_epi16(t, t);
			for (int k = 0; k < 2; k++) {
				__m128i l = _mm_loadu_si128((const __m128i *)(p + (size_t)(y + k) * SW + x));
				__m128i a = _mm_srai_epi16(_mm_add_epi16(mul(_mm_unpacklo_epi8(l, z), yk), tl), 5), b = _mm_srai_epi16(_mm_add_epi16(mul(_mm_unpackhi_epi8(l, z), yk), th), 5);
				_mm_storeu_si128((__m128i *)(d + (size_t)(y + k) * pitch + x), _mm_packus_epi16(a, b));
			}
		}
	}
	bool draw(const BYTE *p)
	{
		const Mark k = read_mark(p, W, H);
		const bool moved = k != mark;
		mark = k;
		bool two = !k.on() && halver.doubled(p, W, H); // (a marked picture is already 1:1)
		int w = two ? W / 2 : W, h = two ? H / 2 : H, gw = 0, gh = 0;
		if (rtx && !shrinker) shrinker.reset(new Shrinker(W, H));
		bool drawn_small = !k.on() && !two && rtx && shrinker->find(p, gw, gh); // (super resolution starts from the pixels the game drew)
		if (drawn_small) { w = gw; h = gh; }
		const int rw = k.on() ? k.w : w, rh = k.on() ? k.h : h;
		const bool small_one = rtx && Enlarger::needed(rw, rh);
		const int tw = small_one ? Enlarger::width(rw) : w, th = small_one ? Enlarger::height(rh) : h;
		if (moved || small_one != enlarged || tw != SW || th != SH) {
			enlarged = small_one;
			if ((tw != SW || th != SH) && !source(tw, th)) return false;
			if (!size()) return false;
		}
		if (two) p = halver.halve(p, W, H);
		if (drawn_small) p = shrinker->shrink(p, w, h);
		if (small_one) p = k.on() ? enlarger.enlarge(p, W, H, k.x, k.y, k.w, k.h) : enlarger.enlarge(p, w, h, 0, 0, w, h);
		D3D11_MAPPED_SUBRESOURCE m;
		CK(ctx->Map(up.Get(), 0, D3D11_MAP_WRITE, 0, &m));
		studio((BYTE *)m.pData, m.RowPitch, p, SW, SH);
		ctx->Unmap(up.Get(), 0);
		ctx->CopyResource(tex.Get(), up.Get());
		return again();
	}
	bool again() // V-Sync: no tearing, and the newest picture takes the place of one still waiting, so nothing queues; without it a variable refresh screen follows the Vita's own rate
	{
		ComPtr<ID3D11Texture2D> b;
		CK(sc->GetBuffer(0, IID_PPV_ARGS(&b)));
		D3D11_VIDEO_PROCESSOR_OUTPUT_VIEW_DESC o = {};
		o.ViewDimension = D3D11_VPOV_DIMENSION_TEXTURE2D;
		ComPtr<ID3D11VideoProcessorOutputView> ov;
		CK(vdev->CreateVideoProcessorOutputView(b.Get(), en.Get(), &o, &ov));
		D3D11_VIDEO_PROCESSOR_STREAM s = {};
		s.Enable = TRUE; s.pInputSurface = iv.Get();
		CK(vctx->VideoProcessorBlt(vp.Get(), ov.Get(), 0, 1, &s));
		LONGLONG q = now();
		CK(sc->Present(0, vsync ? 0 : DXGI_PRESENT_ALLOW_TEARING));
		lastP = now() - q;
		return true;
	}
};

struct Key { WPARAM k; uint32_t b; };
static const Key KEYS[] = {{VK_LEFT, LEFT}, {VK_UP, UP}, {VK_RIGHT, RIGHT}, {VK_DOWN, DOWN}, {'X', CROSS}, {'C', CIRCLE}, {'S', SQUARE}, {'D', TRIANGLE},
	{'Q', L1}, {'E', R1}, {'1', L2}, {'3', R2}, {VK_RETURN, START}, {VK_BACK, SELECT}, {'P', PS}};
enum { SET_TOP = WM_APP, SET_VSYNC, SET_RTX, ASK_CLOSE };

struct WinViewer : Viewer {
	Frames &f;
	ViewOptions o;
	HWND win = nullptr;
	HANDLE arrived = CreateEventW(nullptr, FALSE, FALSE, nullptr), up = CreateEventW(nullptr, TRUE, FALSE, nullptr);
	bool full = false, dirty = false;
	bool screens = false; // the screens changed (HDR turned on or off too)
	bool renew = false;   // the drawing starts again from nothing
	RECT before = {};
	std::thread t;

	WinViewer(Frames &x, const ViewOptions &y) : f(x), o(y)
	{
		f.wake = [this] { SetEvent(arrived); };
		t = std::thread([this] { if (!run()) failed = true; on = false; SetEvent(up); });
		WaitForSingleObject(up, 5000);
	}
	~WinViewer() { close(); t.join(); f.wake = nullptr; CloseHandle(arrived); CloseHandle(up); }
	void close() override { PostMessageW(win, ASK_CLOSE, 0, 0); }
	void top(bool y) override { PostMessageW(win, SET_TOP, y, 0); }
	void title(const std::string &t) override
	{
		wchar_t b[200];
		if (win && MultiByteToWideChar(CP_UTF8, 0, t.c_str(), -1, b, 200)) SetWindowTextW(win, b);
	}
	void vsync(bool y) override { PostMessageW(win, SET_VSYNC, y, 0); }
	void rtx(bool y) override { PostMessageW(win, SET_RTX, y, 0); }

	void fullscreen()
	{
		DWORD st = GetWindowLongW(win, GWL_STYLE);
		if (!full) {
			GetWindowRect(win, &before);
			MONITORINFO m = {sizeof m};
			GetMonitorInfoW(MonitorFromWindow(win, MONITOR_DEFAULTTONEAREST), &m);
			RECT r = m.rcMonitor;
			SetWindowLongW(win, GWL_STYLE, (st & ~(WS_OVERLAPPEDWINDOW)) | WS_POPUP);
			SetWindowPos(win, o.top ? HWND_TOPMOST : HWND_TOP, r.left, r.top, r.right - r.left, r.bottom - r.top, SWP_FRAMECHANGED);
		} else {
			SetWindowLongW(win, GWL_STYLE, (st & ~WS_POPUP) | WS_OVERLAPPEDWINDOW);
			SetWindowPos(win, o.top ? HWND_TOPMOST : HWND_NOTOPMOST, before.left, before.top, before.right - before.left, before.bottom - before.top, SWP_FRAMECHANGED);
		}
		full = !full;
	}
	Place start; // where it opened
	bool moved_by_windows = false; // a screen came or went: where it is now may not be the user's choice
	void keep_place()
	{
		RECT r = before;
		if (o.monitor || moved_by_windows || IsIconic(win) || (!full && !GetWindowRect(win, &r))) return;
		const Place p = {r.left, r.top, r.right - r.left, r.bottom - r.top};
		if (!(p == start)) place_write("viewer", p);
	}
	void let_go() { keys = 0; touch = NO_TOUCH; }
	void point(LPARAM l) { RECT r; GetClientRect(win, &r); touch = touch_at(GET_X_LPARAM(l), GET_Y_LPARAM(l), r.right, r.bottom, f.W, f.H, touch != NO_TOUCH); }
	static LRESULT CALLBACK proc(HWND h, UINT m, WPARAM w, LPARAM l)
	{
		if (m == WM_NCCREATE) { auto *v = (WinViewer *)((CREATESTRUCTW *)l)->lpCreateParams; v->win = h; SetWindowLongPtrW(h, GWLP_USERDATA, (LONG_PTR)v); }
		auto *v = (WinViewer *)GetWindowLongPtrW(h, GWLP_USERDATA);
		return v ? v->message(m, w, l) : DefWindowProcW(h, m, w, l);
	}
	LRESULT message(UINT m, WPARAM w, LPARAM l)
	{
		switch (m) {
		case WM_DISPLAYCHANGE: screens = moved_by_windows = true; [[fallthrough]];
		case WM_SIZE: case WM_MOVE: dirty = true; return 0;
		case WM_ERASEBKGND: return 1;
		case WM_KEYDOWN:
			if (!(l & 0x40000000)) {
				if (w == VK_F11) fullscreen();
				if (w == VK_F2) photo = true;
				if (w == VK_F3) record = true;
				if (w == VK_ESCAPE) { DestroyWindow(win); return 0; }
			}
			for (auto &k : KEYS) if (k.k == w) keys |= k.b;
			return 0;
		case WM_KEYUP: for (auto &k : KEYS) if (k.k == w) keys &= ~k.b; return 0;
		case WM_KILLFOCUS: let_go(); return 0;
		case WM_LBUTTONDOWN: SetCapture(win); point(l); return 0;
		case WM_MOUSEMOVE: if (touch != NO_TOUCH) point(l); return 0;
		case WM_LBUTTONUP: ReleaseCapture(); touch = NO_TOUCH; return 0;
		case WM_CAPTURECHANGED: touch = NO_TOUCH; return 0;
		case WM_SYSCOMMAND: if ((w & 0xfff0) == SC_MAXIMIZE) { fullscreen(); return 0; } break; // the maximize button = full screen
		case SET_TOP: o.top = w != 0; SetWindowPos(win, o.top ? HWND_TOPMOST : HWND_NOTOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE); return 0;
		case SET_VSYNC: o.vsync = w != 0; return 0;
		case SET_RTX: o.rtx = w != 0; renew = true; return 0;
		case ASK_CLOSE: DestroyWindow(win); return 0;
		case WM_DESTROY: keep_place(); on = false; let_go(); PostQuitMessage(0); return 0;
		}
		return DefWindowProcW(win, m, w, l);
	}
	bool run()
	{
		DPI_AWARENESS_CONTEXT dpi = SetThreadDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
		(void)dpi;
		struct Mon { RECT r; int n; };
		std::vector<Mon> mons; // n = the number Windows gives the screen
		EnumDisplayMonitors(nullptr, nullptr, [](HMONITOR h, HDC, LPRECT r, LPARAM p) -> BOOL {
			MONITORINFOEXW i;
			i.cbSize = sizeof i;
			int n = 0;
			if (GetMonitorInfoW(h, &i)) swscanf_s(i.szDevice, L"\\\\.\\DISPLAY%d", &n);
			((std::vector<Mon> *)p)->push_back({*r, n});
			return TRUE;
		}, (LPARAM)&mons);
		RECT m = {0, 0, 1920, 1080};
		for (auto &x : mons) if (!x.r.left && !x.r.top) m = x.r; // the main screen
		for (auto &x : mons) if (x.n == o.monitor) m = x.r;
		HINSTANCE me = GetModuleHandleW(nullptr);
		WNDCLASSW c = {};
		c.lpfnWndProc = proc; c.hInstance = me; c.lpszClassName = L"VitaVista"; c.hCursor = LoadCursorW(nullptr, IDC_ARROW); c.hbrBackground = (HBRUSH)GetStockObject(BLACK_BRUSH); c.hIcon = LoadIconW(me, MAKEINTRESOURCEW(1));
		RegisterClassW(&c);
		RECT r = {0, 0, 1280, 1280 * f.H / f.W};
		AdjustWindowRect(&r, WS_OVERLAPPEDWINDOW, FALSE);
		int w = r.right - r.left, h = r.bottom - r.top;
		start = {(m.left + m.right - w) / 2, (m.top + m.bottom - h) / 2, w, h};
		if (Place p; !o.monitor && place_read("viewer", p)) { // where it was left, if that is still on a screen with its title bar within reach
			const POINT bar = {p.x + p.w / 2, p.y + 15};
			if (MonitorFromPoint(bar, MONITOR_DEFAULTTONULL)) start = p;
		}
		if (!CreateWindowExW(o.top ? WS_EX_TOPMOST : 0, c.lpszClassName, L"Vita Screen", WS_OVERLAPPEDWINDOW, start.x, start.y, start.w, start.h, nullptr, nullptr, me, this)) return false;
		auto v = std::make_unique<Video>();
		auto begin = [&](bool show) {
			v->win = win; v->W = f.W; v->H = f.H; v->rtx = o.rtx; v->vsync = o.vsync;
			if (!v->device()) return false;
			if (show) ShowWindow(win, SW_SHOW);
			dirty = screens = renew = false;
			return v->size();
		};
		bool good = begin(true);
		if (!good) { DestroyWindow(win); return false; }
		SetEvent(up);
		DWORD k = 0;
		HANDLE play = AvSetMmThreadCharacteristicsW(L"Playback", &k);
		// The graphics card can go away under a running program (its driver is updated, or restarts after a fault): begun again, not closed.
		for (int tries = 0; on;) {
			const uint64_t t = SDL_GetTicks();
			good = loop(*v);
			if (!on || (good && !renew)) break;
			if (SDL_GetTicks() - t > 10000) tries = 0;
			bool asked = renew;
			do {
				if (!asked) { SDL_Log("the graphics card stopped answering: again"); if (++tries > 10) break; Sleep(300); }
				asked = false;
				v = nullptr;
				v = std::make_unique<Video>();
				good = begin(false);
			} while (!good && on);
			if (!good) break;
		}
		if (play) AvRevertMmThreadCharacteristics(play);
		if (IsWindow(win)) DestroyWindow(win);
		return good;
	}
	bool loop(Video &v)
	{
		LARGE_INTEGER q;
		QueryPerformanceFrequency(&q);
		uint64_t sum = 0, worst = 0;
		LONGLONG t0 = now();
		int cnt = 0, late = 0, skipped = 0, since = 900, patience = 3;
		bool skip = false, any = false;
		MSG msg;
		while (on) {
			MsgWaitForMultipleObjects(1, &arrived, FALSE, 100, QS_ALLINPUT);
			while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) { TranslateMessage(&msg); DispatchMessageW(&msg); }
			if (!on) break;
			if (renew) return true;
			v.vsync = o.vsync;
			if (dirty && !IsIconic(win)) {
				dirty = false;
				RECT r;
				GetClientRect(win, &r);
				if (r.right > 0 && r.bottom > 0 && (r.right != (LONG)v.cw || r.bottom != (LONG)v.ch || v.mon != MonitorFromWindow(win, MONITOR_DEFAULTTONEAREST) || (screens && v.hdr != (v.rtx && v.screen_hdr())))) { if (!v.size()) return false; if (any) v.again(); }
				screens = false;
			}
			uint64_t came = 0;
			const uint8_t *p = f.take(&came);
			if (!p || IsIconic(win)) continue;
			if (skip) { skip = false; skipped++; continue; }
			if (!v.draw(p)) return false;
			any = true;
			// At exactly the screen's rate one picture can stay queued in Windows for good, a whole frame of delay: leaving one out empties it.
			// If it does not help (a busy graphics card also makes Present slow), the next try comes later and later.
			late = v.lastP > q.QuadPart / 250 ? late + 1 : 0;
			if (++since > 900) patience = 3;
			if (late >= std::max(patience, v.vsync ? 30 : 3)) { if (since < 2 * patience + 60) patience = std::min(patience * 4, 800); late = 0; since = 0; skip = true; }
			uint64_t d = SDL_GetTicksNS() - came;
			sum += d; worst = std::max(worst, d); cnt++;
			if (o.stats && now() - t0 > 3 * q.QuadPart) {
				SDL_Log("%.1f fps, arrival to present %.2f ms (worst %.2f), replaced %d, left out %d", cnt * (double)q.QuadPart / (now() - t0), sum / 1e6 / cnt, worst / 1e6, f.dropped.exchange(0), skipped);
				t0 = now(); sum = worst = 0; cnt = skipped = 0;
			}
		}
		return true;
	}
};

std::unique_ptr<Viewer> Viewer::open(Frames &f, const ViewOptions &o)
{
	auto v = std::make_unique<WinViewer>(f, o);
	if (v->failed) return nullptr;
	return v;
}
