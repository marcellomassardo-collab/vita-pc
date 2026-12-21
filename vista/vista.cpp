// vista: shows the Vita's video (raw NV12, read straight from the USB camera or from stdin) the moment it arrives, with RTX Video Super Resolution and RTX Video HDR.
// There is no queue: a frame that arrives while another is being drawn replaces any older one still waiting.
// vista.exe width height title [--top] [--vsync] [--norsr] [--nohdr] [--plain] [--monitor=N] [--stats] [--capture=DEVICE]
// With --capture the frames also go to stdout, for photos and recordings; the picture never waits for whoever reads them.
#define UNICODE
#define NOMINMAX
#include <windows.h>
#include <windowsx.h>
#include <d3d11_4.h>
#include <dxgi1_6.h>
#include <dwmapi.h>
#include <wrl/client.h>
#include <atomic>
#include <vector>
#include <string>
#include <thread>
#include <mutex>
#include <cstdio>
#include <algorithm>
#include <cmath>
#include <io.h>
#include <fcntl.h>
#pragma comment(lib, "d3d11")
#pragma comment(lib, "dxgi")
#pragma comment(lib, "user32")
#pragma comment(lib, "gdi32")
#pragma comment(lib, "winmm")
#pragma comment(lib, "dwmapi")
#pragma comment(lib, "avrt")
#pragma comment(lib, "shell32")
#include <avrt.h>
#include <emmintrin.h>
#include <dshow.h>
#pragma comment(lib, "strmiids")
#pragma comment(lib, "ole32")
#pragma comment(lib, "oleaut32")
using Microsoft::WRL::ComPtr;
#define CK(x) do { HRESULT _h = (x); if (FAILED(_h)) { fprintf(stderr, "%s -> %08lx\n", #x, _h); return false; } } while (0)

static int W = 960, H = 544; static HWND win; static bool top, rsr = true, hdrWanted = true, vsync, stats, full; static RECT before;
static HANDLE arrived; static std::mutex mx; static std::vector<BYTE> slot[3]; static int ready = -1, writing = 0, reading = 2; static LONGLONG tReady; static std::atomic<bool> ended{false};
static std::atomic<int> dropped{0};
static LONGLONG now() { LARGE_INTEGER t; QueryPerformanceCounter(&t); return t.QuadPart; }

static void publish() { // writing -> ready; an older frame nobody has drawn yet is dropped
	{ std::lock_guard<std::mutex> l(mx); int old = ready; ready = writing; tReady = now(); if (old >= 0) { dropped++; writing = old; } else writing = 3 - ready - reading; }
	SetEvent(arrived);
}

// The Vita's camera through DirectShow: no clock, no queue, each sample is copied and shown.
MIDL_INTERFACE("0579154A-2B53-4994-B0D0-E773148EFF85") ISampleGrabberCB : public IUnknown { virtual HRESULT STDMETHODCALLTYPE SampleCB(double, IMediaSample *) = 0; virtual HRESULT STDMETHODCALLTYPE BufferCB(double, BYTE *, long) = 0; };
MIDL_INTERFACE("6B652FFF-11FE-4fce-92AD-0266B5D7C78F") ISampleGrabber : public IUnknown {
	virtual HRESULT STDMETHODCALLTYPE SetOneShot(BOOL) = 0; virtual HRESULT STDMETHODCALLTYPE SetMediaType(const AM_MEDIA_TYPE *) = 0; virtual HRESULT STDMETHODCALLTYPE GetConnectedMediaType(AM_MEDIA_TYPE *) = 0;
	virtual HRESULT STDMETHODCALLTYPE SetBufferSamples(BOOL) = 0; virtual HRESULT STDMETHODCALLTYPE GetCurrentBuffer(long *, long *) = 0; virtual HRESULT STDMETHODCALLTYPE GetCurrentSample(IMediaSample **) = 0; virtual HRESULT STDMETHODCALLTYPE SetCallback(ISampleGrabberCB *, long) = 0; };
static const GUID CLSID_Grab = {0xC1F400A0, 0x3F08, 0x11d3, {0x9F, 0x0B, 0x00, 0x60, 0x08, 0x03, 0x9E, 0x37}}, CLSID_Null = {0xC1F400A4, 0x3F08, 0x11d3, {0x9F, 0x0B, 0x00, 0x60, 0x08, 0x03, 0x9E, 0x37}};
static const GUID NV12 = {0x3231564E, 0x0000, 0x0010, {0x80, 0x00, 0x00, 0xAA, 0x00, 0x38, 0x9B, 0x71}};
static std::mutex mo; static std::vector<BYTE> copy; static bool copyNew; static HANDLE copied;
static std::atomic<LONGLONG> lastFrame{0};
// "Light" 960x544: whole luma, colour with half the rows of NV12, 17% less to send, so no frame waits for the one before it on USB 2.0.
// The plugin offers it as the NV12 size with the same bytes, 800x544. Each colour row sits between two NV12 rows: they are 3/4 of the near one and 1/4 of the next.
static bool light, lightWanted = true;
static void unpack(BYTE *d, const BYTE *p) {
	size_t Y = (size_t)W * H; int R = H / 4; memcpy(d, p, Y); d += Y; p += Y;
	for (int k = 0; k < R; k++) for (int j = 0; j < 2; j++) { const BYTE *a = p + (size_t)k * W, *b = p + (size_t)std::clamp(k + (j ? 1 : -1), 0, R - 1) * W; BYTE *o = d + (size_t)(2 * k + j) * W; for (int x = 0; x < W; x++) o[x] = (BYTE)((3 * a[x] + b[x] + 2) >> 2); }
}
struct Grab : ISampleGrabberCB {
	ULONG STDMETHODCALLTYPE AddRef() { return 2; } ULONG STDMETHODCALLTYPE Release() { return 1; }
	HRESULT STDMETHODCALLTYPE QueryInterface(REFIID i, void **p) { if (i == __uuidof(ISampleGrabberCB) || i == IID_IUnknown) { *p = this; return S_OK; } *p = 0; return E_NOINTERFACE; }
	HRESULT STDMETHODCALLTYPE SampleCB(double, IMediaSample *) { return S_OK; }
	HRESULT STDMETHODCALLTYPE BufferCB(double, BYTE *p, long n) {
		size_t N = (size_t)W * H * 3 / 2; if ((size_t)n < (light ? (size_t)W * H * 5 / 4 : N)) return S_OK; // (a frame cut short is not shown)
		auto put = [&](BYTE *d) { if (light) unpack(d, p); else memcpy(d, p, N); };
		if (stats) { LARGE_INTEGER f; QueryPerformanceFrequency(&f); LONGLONG t = now(), g = lastFrame ? (t - lastFrame) * 1000 / f.QuadPart : 0; if (g > 60) { SYSTEMTIME c; GetLocalTime(&c); fprintf(stderr, "%02d:%02d:%02d no frame for %lld ms\n", c.wHour, c.wMinute, c.wSecond, g); } }
		put(slot[writing].data()); publish(); lastFrame = now();
		{ std::lock_guard<std::mutex> l(mo); put(copy.data()); copyNew = true; } SetEvent(copied); return S_OK;
	}
};
static void sender() { // frames for photos and recordings
	std::vector<BYTE> b(copy.size()); HANDLE o = GetStdHandle(STD_OUTPUT_HANDLE);
	for (;;) { WaitForSingleObject(copied, INFINITE); { std::lock_guard<std::mutex> l(mo); if (!copyNew) continue; b.swap(copy); copyNew = false; }
		size_t k = 0; while (k < b.size()) { DWORD g = 0; if (!WriteFile(o, b.data() + k, (DWORD)(b.size() - k), &g, 0) || !g) return; k += g; } }
}
static ComPtr<IMediaControl> graph;
static bool capture(const std::wstring &name) {
	CK(CoInitializeEx(0, COINIT_MULTITHREADED)); copy.assign((size_t)W * H * 3 / 2, 0); copied = CreateEventW(0, FALSE, FALSE, 0);
	ComPtr<ICreateDevEnum> de; CK(CoCreateInstance(CLSID_SystemDeviceEnum, 0, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&de))); ComPtr<IEnumMoniker> em; if (de->CreateClassEnumerator(CLSID_VideoInputDeviceCategory, &em, 0) != S_OK) return false;
	ComPtr<IMoniker> mk; ComPtr<IBaseFilter> cam;
	while (!cam && em->Next(1, &mk, 0) == S_OK) { ComPtr<IPropertyBag> b; VARIANT v; VariantInit(&v); if (SUCCEEDED(mk->BindToStorage(0, 0, IID_PPV_ARGS(&b))) && SUCCEEDED(b->Read(L"FriendlyName", &v, 0)) && name == v.bstrVal) mk->BindToObject(0, 0, IID_PPV_ARGS(&cam)); VariantClear(&v); }
	if (!cam) { fprintf(stderr, "camera not found\n"); return false; }
	ComPtr<IGraphBuilder> g; CK(CoCreateInstance(CLSID_FilterGraph, 0, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&g))); ComPtr<ICaptureGraphBuilder2> cb; CK(CoCreateInstance(CLSID_CaptureGraphBuilder2, 0, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&cb))); CK(cb->SetFiltergraph(g.Get())); CK(g->AddFilter(cam.Get(), L"cam"));
	ComPtr<IAMStreamConfig> sc; CK(cb->FindInterface(&PIN_CATEGORY_CAPTURE, &MEDIATYPE_Video, cam.Get(), IID_PPV_ARGS(&sc))); int cnt = 0, sz = 0; CK(sc->GetNumberOfCapabilities(&cnt, &sz)); std::vector<BYTE> caps(sz); bool set = false;
	for (int pass = lightWanted && W == 960 && H == 544 ? 0 : 1; pass < 2 && !set; pass++) for (int i = 0; i < cnt && !set; i++) { AM_MEDIA_TYPE *t = 0; if (FAILED(sc->GetStreamCaps(i, &t, caps.data()))) continue;
		if (t->subtype == NV12 && t->formattype == FORMAT_VideoInfo) { auto *v = (VIDEOINFOHEADER *)t->pbFormat; if (v->bmiHeader.biWidth == (pass ? W : 800) && abs(v->bmiHeader.biHeight) == H) { v->AvgTimePerFrame = 166667; set = SUCCEEDED(sc->SetFormat(t)); light = set && !pass; } }
		if (t->cbFormat) CoTaskMemFree(t->pbFormat); CoTaskMemFree(t); }
	fprintf(stderr, "%s\n", light ? "light 960x544" : "plain NV12");
	if (!set) { fprintf(stderr, "no NV12 %dx%d\n", W, H); return false; }
	ComPtr<IBaseFilter> gr, nl; CK(CoCreateInstance(CLSID_Grab, 0, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&gr))); CK(CoCreateInstance(CLSID_Null, 0, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&nl))); ComPtr<ISampleGrabber> sg; CK(gr->QueryInterface(__uuidof(ISampleGrabber), (void **)sg.GetAddressOf()));
	AM_MEDIA_TYPE t = {}; t.majortype = MEDIATYPE_Video; t.subtype = NV12; CK(sg->SetMediaType(&t)); sg->SetBufferSamples(FALSE); sg->SetOneShot(FALSE); static Grab grab; CK(sg->SetCallback(&grab, 1));
	CK(g->AddFilter(gr.Get(), L"grab")); CK(g->AddFilter(nl.Get(), L"null")); CK(cb->RenderStream(&PIN_CATEGORY_CAPTURE, &MEDIATYPE_Video, cam.Get(), gr.Get(), nl.Get()));
	ComPtr<IMediaFilter> mf; CK(g.As(&mf)); mf->SetSyncSource(0); CK(g.As(&graph)); std::thread(sender).detach(); HRESULT h = S_OK; for (int i = 0; i < 20 && FAILED(h = graph->Run()); i++) { graph->Stop(); Sleep(250); } // (a reader that has just closed can still hold the camera)
	CK(h); return true;
}

static void reader() {
	DWORD k = 0; AvSetMmThreadCharacteristicsW(L"Playback", &k);
	HANDLE in = GetStdHandle(STD_INPUT_HANDLE); size_t N = (size_t)W * H * 3 / 2;
	for (;;) {
		BYTE *p = slot[writing].data(); size_t n = 0;
		while (n < N) { DWORD g = 0; if (!ReadFile(in, p + n, (DWORD)(N - n), &g, 0) || !g) { ended = true; SetEvent(arrived); return; } n += g; }
		publish();
	}
}

// PSP pictures come at 480x272 doubled by the Vita: super resolution would sharpen the doubled pixels (and the dots of 16-bit colour).
// Seen from the edges: in a doubled picture there are none inside a pair of columns or rows, only between pairs. Then each 2x2 becomes one pixel again.
static int SW, SH; static std::vector<BYTE> half;
// The emulators (Saturn, PS1, Flycast) send their picture 1:1 while this window is open, and say in row 0 where it is and its shape:
// 80 cells of 4 pixels (lit = 1: white before, dark gray now): A5 5A, x y w h in 11 bits, shape an:ad in 6 bits (0:0 = the picture's own), the sum of the bytes.
// Only that rectangle goes to super resolution, drawn with its shape: no squares from a stretched picture to sharpen.
static RECT crop = {}; static int cropAn = 0, cropAd = 0;
static bool mark(const BYTE *p, RECT &r, int &an, int &ad) {
	BYTE b[10] = {}; for (int i = 0; i < 80; i++) if (p[4 * i + 2] > 32) b[i / 8] |= 0x80 >> (i % 8);
	if (b[0] != 0xA5 || b[1] != 0x5A) return false; BYTE sum = 0; for (int i = 0; i < 9; i++) sum += b[i]; if (sum != b[9]) return false;
	unsigned long long q = 0; for (int i = 0; i < 7; i++) q = q << 8 | b[2 + i]; q <<= 8;
	int x = (int)(q >> 53 & 2047), y = (int)(q >> 42 & 2047), w = (int)(q >> 31 & 2047), h = (int)(q >> 20 & 2047); an = (int)(q >> 14 & 63); ad = (int)(q >> 8 & 63);
	if (w < 16 || h < 16 || x + w > W || y + h > H) return false; r = {x, y, x + w, y + h}; return true;
}
static bool doubled(const BYTE *p) {
	static bool is = false; static int votes = 0; int in = 0, out = 0; const int T = 24;
	for (int y = 0; y + 2 < H; y += 4) { const BYTE *a = p + (size_t)y * W, *b = a + W, *c = b + W; for (int x = 0; x + 2 < W; x += 2) { in += (abs(a[x] - a[x + 1]) > T) + (abs(a[x] - b[x]) > T); out += (abs(a[x + 1] - a[x + 2]) > T) + (abs(b[x] - c[x]) > T); } }
	bool now = in + out < 100 ? is : in * 4 < out; votes = now != is ? votes + 1 : 0; if (votes >= 3) { is = now; votes = 0; } return is;
}
static const BYTE *halve(const BYTE *p) {
	int w = W / 2, h = H / 2; half.resize((size_t)w * h * 3 / 2); BYTE *o = half.data(); const BYTE *c = p + (size_t)W * H;
	for (int y = 0; y < h; y++, o += w) { const BYTE *a = p + (size_t)2 * y * W, *b = a + W; for (int x = 0; x < w; x++) o[x] = (BYTE)((a[2 * x] + a[2 * x + 1] + b[2 * x] + b[2 * x + 1] + 2) >> 2); }
	for (int y = 0; y < h / 2; y++, o += w) { const BYTE *a = c + (size_t)2 * y * W, *b = a + W; for (int x = 0; x < w; x += 2) for (int k = 0; k < 2; k++) o[x + k] = (BYTE)((a[2 * x + k] + a[2 * x + 2 + k] + b[2 * x + k] + b[2 * x + 2 + k] + 2) >> 2); }
	return half.data();
}

struct Video {
	ComPtr<ID3D11Device> dev; ComPtr<ID3D11DeviceContext> ctx; ComPtr<ID3D11VideoDevice> vdev; ComPtr<ID3D11VideoContext1> vctx; ComPtr<IDXGIFactory6> fac;
	ComPtr<IDXGISwapChain3> sc; ComPtr<ID3D11VideoProcessorEnumerator> en; ComPtr<ID3D11VideoProcessor> vp; ComPtr<ID3D11Texture2D> tex, up; ComPtr<ID3D11VideoProcessorInputView> iv;
	UINT cw = 0, ch = 0; bool hdr = false; UINT flags = DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING; HMONITOR mon = 0;
	bool device() {
		CK(CreateDXGIFactory2(0, IID_PPV_ARGS(&fac))); ComPtr<IDXGIAdapter1> a;
		for (UINT i = 0; fac->EnumAdapterByGpuPreference(i, DXGI_GPU_PREFERENCE_HIGH_PERFORMANCE, IID_PPV_ARGS(&a)) == S_OK; i++) { DXGI_ADAPTER_DESC1 d; a->GetDesc1(&d); if (d.VendorId == 0x10de) break; a.Reset(); }
		CK(D3D11CreateDevice(a.Get(), a ? D3D_DRIVER_TYPE_UNKNOWN : D3D_DRIVER_TYPE_HARDWARE, 0, D3D11_CREATE_DEVICE_VIDEO_SUPPORT | D3D11_CREATE_DEVICE_BGRA_SUPPORT, 0, 0, D3D11_SDK_VERSION, &dev, 0, &ctx));
		CK(dev.As(&vdev)); ComPtr<ID3D11VideoContext> v; CK(ctx.As(&v)); CK(v.As(&vctx));
		ComPtr<IDXGIDevice1> dd; CK(dev.As(&dd)); dd->SetMaximumFrameLatency(1); dd->SetGPUThreadPriority(7);
		return source(W, H);
	}
	bool source(int w, int h) {
		SW = w; SH = h; tex.Reset(); up.Reset(); D3D11_TEXTURE2D_DESC t = {}; t.Width = SW; t.Height = SH; t.MipLevels = t.ArraySize = 1; t.Format = DXGI_FORMAT_NV12; t.SampleDesc.Count = 1; t.BindFlags = D3D11_BIND_DECODER;
		CK(dev->CreateTexture2D(&t, 0, &tex)); t.BindFlags = 0; t.Usage = D3D11_USAGE_STAGING; t.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE; CK(dev->CreateTexture2D(&t, 0, &up)); return true;
	}
	bool screenHdr() {
		ComPtr<IDXGIFactory1> f; if (FAILED(CreateDXGIFactory1(IID_PPV_ARGS(&f)))) return false; ComPtr<IDXGIAdapter1> a;
		for (UINT i = 0; f->EnumAdapters1(i, &a) == S_OK; i++) { ComPtr<IDXGIOutput> o; for (UINT j = 0; a->EnumOutputs(j, &o) == S_OK; j++) { ComPtr<IDXGIOutput6> o6; DXGI_OUTPUT_DESC1 d;
			if (SUCCEEDED(o.As(&o6)) && SUCCEEDED(o6->GetDesc1(&d)) && d.Monitor == mon) return d.ColorSpace == DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020; } }
		return false;
	}
	bool size() { // (again when the window changes size or screen)
		RECT r; GetClientRect(win, &r); cw = std::max(1L, r.right); ch = std::max(1L, r.bottom); mon = MonitorFromWindow(win, MONITOR_DEFAULTTONEAREST); hdr = hdrWanted && screenHdr();
		DXGI_FORMAT f = hdr ? DXGI_FORMAT_R10G10B10A2_UNORM : DXGI_FORMAT_B8G8R8A8_UNORM;
		if (!sc) {
			DXGI_SWAP_CHAIN_DESC1 d = {}; d.Width = cw; d.Height = ch; d.Format = f; d.SampleDesc.Count = 1; d.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT; d.BufferCount = 4; d.Scaling = DXGI_SCALING_NONE; d.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD; d.Flags = flags;
			ComPtr<IDXGISwapChain1> s; CK(fac->CreateSwapChainForHwnd(dev.Get(), win, &d, 0, 0, &s)); CK(s.As(&sc)); fac->MakeWindowAssociation(win, DXGI_MWA_NO_ALT_ENTER);
		} else { DXGI_SWAP_CHAIN_DESC1 o; CK(sc->GetDesc1(&o)); if (o.Width != cw || o.Height != ch || o.Format != f) { ctx->ClearState(); CK(sc->ResizeBuffers(4, cw, ch, f, flags)); } }
		sc->SetColorSpace1(hdr ? DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020 : DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709);
		D3D11_VIDEO_PROCESSOR_CONTENT_DESC c = {D3D11_VIDEO_FRAME_FORMAT_PROGRESSIVE, {60, 1}, (UINT)SW, (UINT)SH, {60, 1}, cw, ch, D3D11_VIDEO_USAGE_PLAYBACK_NORMAL};
		vp.Reset(); en.Reset(); iv.Reset(); CK(vdev->CreateVideoProcessorEnumerator(&c, &en)); CK(vdev->CreateVideoProcessor(en.Get(), 0, &vp));
		D3D11_VIDEO_PROCESSOR_INPUT_VIEW_DESC i = {}; i.ViewDimension = D3D11_VPIV_DIMENSION_TEXTURE2D; CK(vdev->CreateVideoProcessorInputView(tex.Get(), en.Get(), &i, &iv));
		vctx->VideoProcessorSetStreamFrameFormat(vp.Get(), 0, D3D11_VIDEO_FRAME_FORMAT_PROGRESSIVE); vctx->VideoProcessorSetStreamAutoProcessingMode(vp.Get(), 0, FALSE);
		vctx->VideoProcessorSetStreamColorSpace1(vp.Get(), 0, SPACE_IN); vctx->VideoProcessorSetOutputColorSpace1(vp.Get(), hdr ? DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020 : DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709);
		D3D11_VIDEO_COLOR black = {}; black.RGBA.A = 1; vctx->VideoProcessorSetOutputBackgroundColor(vp.Get(), FALSE, &black);
		const bool cut = crop.right > 0; RECT src = cut ? crop : RECT{0, 0, SW, SH}; const double pw = src.right - src.left, ph = src.bottom - src.top;
		const double vw = cut && cropAn ? ph * cropAn / cropAd : pw; // (the shape it is meant to be seen with)
		double s = std::min(cw / vw, ch / ph); LONG w = std::lround(vw * s), h = std::lround(ph * s), x = ((LONG)cw - w) / 2, y = ((LONG)ch - h) / 2;
		RECT dst = {x, y, x + w, y + h}, all = {0, 0, (LONG)cw, (LONG)ch};
		vctx->VideoProcessorSetStreamSourceRect(vp.Get(), 0, TRUE, &src); vctx->VideoProcessorSetStreamDestRect(vp.Get(), 0, TRUE, &dst); vctx->VideoProcessorSetOutputTargetRect(vp.Get(), TRUE, &all);
		static const GUID PPE = {0xd43ce1b3, 0x1f4b, 0x48ac, {0xba, 0xee, 0xc3, 0xc2, 0x53, 0x75, 0xe6, 0xf7}}, THDR = {0xfdd62bb4, 0x620b, 0x4fd7, {0x9a, 0xb3, 0x1e, 0x59, 0xd0, 0xd5, 0x44, 0xb3}};
		struct { UINT v, m, on; } a = {1, 2, rsr && s > 1.0}; HRESULT h1 = vctx->VideoProcessorSetStreamExtension(vp.Get(), 0, &PPE, sizeof a, &a), h2 = S_FALSE; UINT can = 0;
		if (hdr) { vctx->VideoProcessorGetStreamExtension(vp.Get(), 0, &THDR, sizeof can, &can); struct { UINT v, m, on : 1, res : 31; } b = {4, 3, 1, 0}; h2 = vctx->VideoProcessorSetStreamExtension(vp.Get(), 0, &THDR, sizeof b, &b); }
		MONITORINFOEXW mi = {}; mi.cbSize = sizeof mi; GetMonitorInfoW(MonitorFromWindow(win, MONITOR_DEFAULTTONEAREST), &mi); fprintf(stderr, "%ls: ", mi.szDevice); // (which screen: VSR on the laptop panel, wired to the Intel card)
		fprintf(stderr, "window %ux%u, picture %dx%d (%s %ldx%ld), super resolution %s, HDR screen %s, RTX HDR %s\n", cw, ch, SW, SH, cut ? "cut" : "whole", src.right - src.left, src.bottom - src.top, a.on && SUCCEEDED(h1) ? "on" : "off", hdr ? "yes" : "no", h2 == S_OK && can ? "on" : "off"); fflush(stderr); return true;
	}
	// The Vita sends full range with the BT.601 matrix (as JPEG does); super resolution and RTX HDR are made for video, 16-235 with BT.709: without this blacks are crushed and whites burnt.
	static void studio(BYTE *d, size_t pitch, const BYTE *p) {
		static const __m128i z = _mm_setzero_si128(), h = _mm_set1_epi16(128), lo = _mm_set1_epi16(0xff), yk = _mm_set1_epi16(28142), y0 = _mm_set1_epi16(16 * 32 + 16); // 219/255 * 2^15
		auto q = [](double v) { return _mm_set1_epi16((short)std::lround(v * 32768)); };
		static const __m128i yu = q(-.11819 * 219 / 255), yv = q(-.21268 * 219 / 255), uu = q(1.01864 * 224 / 255), uv = q(.11461 * 224 / 255), vu = q(.07505 * 224 / 255), vv = q(1.02532 * 224 / 255), c0 = _mm_set1_epi16(128 * 32 + 16);
		auto mul = [](__m128i a, __m128i k) { return _mm_mulhi_epi16(_mm_slli_epi16(a, 6), k); }; // a * k in 1/32
		const BYTE *c = p + (size_t)SW * SH; BYTE *e = d + pitch * SH;
		for (int y = 0; y < SH; y += 2) for (int x = 0; x + 16 <= SW; x += 16) {
			__m128i w = _mm_loadu_si128((const __m128i *)(c + (size_t)(y / 2) * SW + x)), u = _mm_sub_epi16(_mm_and_si128(w, lo), h), v = _mm_sub_epi16(_mm_srli_epi16(w, 8), h);
			__m128i un = _mm_srai_epi16(_mm_add_epi16(_mm_add_epi16(mul(u, uu), mul(v, uv)), c0), 5), vn = _mm_srai_epi16(_mm_add_epi16(_mm_add_epi16(mul(u, vu), mul(v, vv)), c0), 5);
			_mm_storeu_si128((__m128i *)(e + (size_t)(y / 2) * pitch + x), _mm_packus_epi16(_mm_unpacklo_epi16(un, vn), _mm_unpackhi_epi16(un, vn)));
			__m128i t = _mm_add_epi16(_mm_add_epi16(mul(u, yu), mul(v, yv)), y0), tl = _mm_unpacklo_epi16(t, t), th = _mm_unpackhi_epi16(t, t);
			for (int k = 0; k < 2; k++) { __m128i l = _mm_loadu_si128((const __m128i *)(p + (size_t)(y + k) * SW + x));
				__m128i a = _mm_srai_epi16(_mm_add_epi16(mul(_mm_unpacklo_epi8(l, z), yk), tl), 5), b = _mm_srai_epi16(_mm_add_epi16(mul(_mm_unpackhi_epi8(l, z), yk), th), 5);
				_mm_storeu_si128((__m128i *)(d + (size_t)(y + k) * pitch + x), _mm_packus_epi16(a, b)); }
		}
	}
	static constexpr DXGI_COLOR_SPACE_TYPE SPACE_IN = DXGI_COLOR_SPACE_YCBCR_STUDIO_G22_LEFT_P709;
	LONGLONG lastP = 0; double tu = 0, tb = 0, tp = 0; // where the time goes (--stats)
	bool draw(const BYTE *p) {
		LONGLONG a = now(); RECT r; int an = 0, ad = 0; const bool mk = mark(p, r, an, ad);
		if (mk != (crop.right > 0) || (mk && (memcmp(&r, &crop, sizeof r) || an != cropAn || ad != cropAd))) { crop = mk ? r : RECT{}; cropAn = an; cropAd = ad; if (SW != W && !source(W, H)) return false; if (!size()) return false; }
		bool two = !mk && doubled(p); if (two != (SW != W)) { if (!source(two ? W / 2 : W, two ? H / 2 : H) || !size()) return false; } if (two) p = halve(p);
		D3D11_MAPPED_SUBRESOURCE m; CK(ctx->Map(up.Get(), 0, D3D11_MAP_WRITE, 0, &m));
		studio((BYTE *)m.pData, m.RowPitch, p);
		ctx->Unmap(up.Get(), 0); ctx->CopyResource(tex.Get(), up.Get()); tu += now() - a; return again();
	}
	bool again() { // V-Sync: no tearing, and the newest picture takes the place of one still waiting, so nothing queues; without it a variable refresh screen follows the Vita's own rate
		LONGLONG t = now();
		ComPtr<ID3D11Texture2D> b; CK(sc->GetBuffer(0, IID_PPV_ARGS(&b))); D3D11_VIDEO_PROCESSOR_OUTPUT_VIEW_DESC o = {}; o.ViewDimension = D3D11_VPOV_DIMENSION_TEXTURE2D; ComPtr<ID3D11VideoProcessorOutputView> ov;
		CK(vdev->CreateVideoProcessorOutputView(b.Get(), en.Get(), &o, &ov)); D3D11_VIDEO_PROCESSOR_STREAM s = {}; s.Enable = TRUE; s.pInputSurface = iv.Get();
		CK(vctx->VideoProcessorBlt(vp.Get(), ov.Get(), 0, 1, &s)); LONGLONG q = now(); tb += q - t; CK(sc->Present(0, vsync ? 0 : DXGI_PRESENT_ALLOW_TEARING)); lastP = now() - q; tp += lastP; return true;
	}
};

static void fullscreen() {
	DWORD st = GetWindowLongW(win, GWL_STYLE);
	if (!full) {
		GetWindowRect(win, &before); MONITORINFO m = {sizeof m}; GetMonitorInfoW(MonitorFromWindow(win, MONITOR_DEFAULTTONEAREST), &m); RECT r = m.rcMonitor;
		SetWindowLongW(win, GWL_STYLE, (st & ~(WS_OVERLAPPEDWINDOW)) | WS_POPUP); SetWindowPos(win, top ? HWND_TOPMOST : HWND_TOP, r.left, r.top, r.right - r.left, r.bottom - r.top, SWP_FRAMECHANGED);
	} else { SetWindowLongW(win, GWL_STYLE, (st & ~WS_POPUP) | WS_OVERLAPPEDWINDOW); SetWindowPos(win, top ? HWND_TOPMOST : HWND_NOTOPMOST, before.left, before.top, before.right - before.left, before.bottom - before.top, SWP_FRAMECHANGED); }
	full = !full;
}
static bool dirty;
static LRESULT CALLBACK proc(HWND h, UINT m, WPARAM w, LPARAM l) {
	switch (m) {
	case WM_SIZE: case WM_DISPLAYCHANGE: case WM_MOVE: dirty = true; return 0;
	case WM_ERASEBKGND: return 1;
	case WM_KEYDOWN: if (w == VK_F11 && !(l & 0x40000000)) fullscreen(); if (w == VK_ESCAPE) DestroyWindow(h); return 0;
	case WM_SYSCOMMAND: if ((w & 0xfff0) == SC_MAXIMIZE) { fullscreen(); return 0; } break; // the maximize button = full screen
	case WM_APP: top = w != 0; SetWindowPos(h, top ? HWND_TOPMOST : HWND_NOTOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE); return 0; // always on top, on or off
	case WM_APP + 1: vsync = w != 0; return 0;
	case WM_DESTROY: ended = true; PostQuitMessage(0); return 0;
	}
	return DefWindowProcW(h, m, w, l);
}

int wmain(int n, wchar_t **a) {
	const wchar_t *title = L"PS Vita"; int screen = -1; std::wstring cam; if (n > 2) { W = _wtoi(a[1]); H = _wtoi(a[2]); } if (n > 3) title = a[3];
	for (int i = 4; i < n; i++) { std::wstring s = a[i]; if (s == L"--top") top = true; if (s == L"--vsync") vsync = true; if (s == L"--norsr") rsr = false; if (s == L"--plain") lightWanted = false; if (s == L"--nohdr") hdrWanted = false; if (s == L"--stats") stats = true; if (!s.rfind(L"--monitor=", 0)) screen = _wtoi(s.c_str() + 10); if (!s.rfind(L"--capture=", 0)) cam = s.substr(10); }
	if (W < 16 || H < 16 || W > 4096 || H > 4096) return 2;
	_setmode(_fileno(stdin), _O_BINARY); _setmode(_fileno(stdout), _O_BINARY); SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2); SetPriorityClass(GetCurrentProcess(), HIGH_PRIORITY_CLASS); timeBeginPeriod(1);
	for (auto &s : slot) s.assign((size_t)W * H * 3 / 2, 0); arrived = CreateEventW(0, FALSE, FALSE, 0);
	struct Mon { RECT r; int n; }; std::vector<Mon> mons; // n = the number Windows gives the screen
	EnumDisplayMonitors(0, 0, [](HMONITOR h, HDC, LPRECT r, LPARAM p) -> BOOL { MONITORINFOEXW i; i.cbSize = sizeof i; int n = 0; if (GetMonitorInfoW(h, &i)) swscanf_s(i.szDevice, L"\\\\.\\DISPLAY%d", &n); ((std::vector<Mon> *)p)->push_back({*r, n}); return TRUE; }, (LPARAM)&mons);
	RECT m = {0, 0, 1920, 1080}; if (!mons.empty()) m = std::max_element(mons.begin(), mons.end(), [](const Mon &x, const Mon &y) { return x.r.bottom - x.r.top < y.r.bottom - y.r.top; })->r; // the tallest one
	for (auto &x : mons) if (x.n == screen) m = x.r;
	WNDCLASSW c = {}; c.lpfnWndProc = proc; c.hInstance = GetModuleHandleW(0); c.lpszClassName = L"VitaVista"; c.hCursor = LoadCursorW(0, IDC_ARROW); c.hbrBackground = (HBRUSH)GetStockObject(BLACK_BRUSH); RegisterClassW(&c);
	RECT r = {0, 0, 1280, 1280 * H / W}; AdjustWindowRect(&r, WS_OVERLAPPEDWINDOW, FALSE); int w = r.right - r.left, h = r.bottom - r.top;
	win = CreateWindowExW(top ? WS_EX_TOPMOST : 0, c.lpszClassName, title, WS_OVERLAPPEDWINDOW, (m.left + m.right - w) / 2, (m.top + m.bottom - h) / 2, w, h, 0, 0, c.hInstance, 0);
	Video v; if (!v.device()) return 3; ShowWindow(win, SW_SHOW); if (!v.size()) return 4; dirty = false; if (cam.empty()) std::thread(reader).detach(); else if (!capture(cam)) return 7; DWORD k = 0; AvSetMmThreadCharacteristicsW(L"Playback", &k);
	LARGE_INTEGER f; QueryPerformanceFrequency(&f); LONGLONG sum = 0, worst = 0, t0 = now(); int cnt = 0; int late = 0, skipped = 0, sinceSkip = 900, patience = 3; bool skip = false; bool any = false; MSG msg;
	while (!ended) {
		MsgWaitForMultipleObjects(1, &arrived, FALSE, 100, QS_ALLINPUT);
		while (PeekMessageW(&msg, 0, 0, 0, PM_REMOVE)) { TranslateMessage(&msg); DispatchMessageW(&msg); }
		if (ended) break;
		if (dirty && !IsIconic(win)) { dirty = false; RECT q; GetClientRect(win, &q); if (q.right > 0 && q.bottom > 0 && (q.right != (LONG)v.cw || q.bottom != (LONG)v.ch || v.mon != MonitorFromWindow(win, MONITOR_DEFAULTTONEAREST))) { if (!v.size()) return 5; if (any) v.again(); } }
		LONGLONG tr = 0; bool got = false; { std::lock_guard<std::mutex> l(mx); if (ready >= 0) { reading = ready; ready = -1; tr = tReady; got = true; } }
		if (!got || IsIconic(win)) continue;
		if (skip) { skip = false; skipped++; continue; }
		if (!v.draw(slot[reading].data())) return 6; any = true;
		// At exactly the screen's rate one picture can stay queued in Windows for good, a whole frame of delay: leaving one out empties it.
		// If it does not help (a busy graphics card also makes Present slow), the next try comes later and later.
		late = v.lastP > f.QuadPart / 250 ? late + 1 : 0; sinceSkip++; if (sinceSkip > 900) patience = 3;
		if (late >= std::max(patience, vsync ? 30 : 3)) { if (sinceSkip < 2 * patience + 60) patience = std::min(patience * 4, 800); late = 0; sinceSkip = 0; skip = true; }
		LONGLONG d = now() - tr; sum += d; worst = std::max(worst, d); cnt++;
		if (stats && now() - t0 > 3 * f.QuadPart) { fprintf(stderr, "%.1f fps, arrival to present %.2f ms (worst %.2f: upload %.2f, draw %.2f, present %.2f), replaced %d, left out %d\n", cnt * (double)f.QuadPart / (now() - t0), sum * 1000.0 / f.QuadPart / cnt, worst * 1000.0 / f.QuadPart, v.tu * 1000 / f.QuadPart / cnt, v.tb * 1000 / f.QuadPart / cnt, v.tp * 1000 / f.QuadPart / cnt, dropped.exchange(0), skipped); fflush(stderr); t0 = now(); sum = worst = 0; cnt = 0; skipped = 0; v.tu = v.tb = v.tp = 0; }
	}
	if (graph) graph->Stop(); // (the camera is left clean for the next time)
	ExitProcess(0);
}
