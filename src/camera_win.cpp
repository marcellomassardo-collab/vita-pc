// The Vita's camera through DirectShow: no clock, no queue, each picture is passed on the moment it arrives.
#define UNICODE
#define NOMINMAX
#include "camera.h"
#include <SDL3/SDL_log.h>
#include <windows.h>
#include <dshow.h>
#include <wrl/client.h>
#include <cstdlib>
#pragma comment(lib, "strmiids")
#pragma comment(lib, "ole32")
#pragma comment(lib, "oleaut32")
using Microsoft::WRL::ComPtr;
#define CK(x) do { HRESULT _h = (x); if (FAILED(_h)) { SDL_Log("%s -> %08lx", #x, _h); return false; } } while (0)

MIDL_INTERFACE("0579154A-2B53-4994-B0D0-E773148EFF85") ISampleGrabberCB : public IUnknown {
	virtual HRESULT STDMETHODCALLTYPE SampleCB(double, IMediaSample *) = 0;
	virtual HRESULT STDMETHODCALLTYPE BufferCB(double, BYTE *, long) = 0;
};
MIDL_INTERFACE("6B652FFF-11FE-4fce-92AD-0266B5D7C78F") ISampleGrabber : public IUnknown {
	virtual HRESULT STDMETHODCALLTYPE SetOneShot(BOOL) = 0;
	virtual HRESULT STDMETHODCALLTYPE SetMediaType(const AM_MEDIA_TYPE *) = 0;
	virtual HRESULT STDMETHODCALLTYPE GetConnectedMediaType(AM_MEDIA_TYPE *) = 0;
	virtual HRESULT STDMETHODCALLTYPE SetBufferSamples(BOOL) = 0;
	virtual HRESULT STDMETHODCALLTYPE GetCurrentBuffer(long *, long *) = 0;
	virtual HRESULT STDMETHODCALLTYPE GetCurrentSample(IMediaSample **) = 0;
	virtual HRESULT STDMETHODCALLTYPE SetCallback(ISampleGrabberCB *, long) = 0;
};
static const GUID CLSID_Grab = {0xC1F400A0, 0x3F08, 0x11d3, {0x9F, 0x0B, 0x00, 0x60, 0x08, 0x03, 0x9E, 0x37}};
static const GUID CLSID_Null = {0xC1F400A4, 0x3F08, 0x11d3, {0x9F, 0x0B, 0x00, 0x60, 0x08, 0x03, 0x9E, 0x37}};
static const GUID NV12 = {0x3231564E, 0x0000, 0x0010, {0x80, 0x00, 0x00, 0xAA, 0x00, 0x38, 0x9B, 0x71}};

struct Com { HRESULT h = CoInitializeEx(nullptr, COINIT_MULTITHREADED); ~Com() { if (SUCCEEDED(h)) CoUninitialize(); } };

static ComPtr<IMoniker> vita_camera()
{
	ComPtr<ICreateDevEnum> de;
	ComPtr<IEnumMoniker> em;
	if (FAILED(CoCreateInstance(CLSID_SystemDeviceEnum, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&de))) || de->CreateClassEnumerator(CLSID_VideoInputDeviceCategory, &em, 0) != S_OK) return nullptr;
	for (ComPtr<IMoniker> mk; em->Next(1, &mk, nullptr) == S_OK; mk.Reset()) {
		ComPtr<IPropertyBag> b;
		VARIANT v;
		VariantInit(&v);
		bool it = SUCCEEDED(mk->BindToStorage(nullptr, nullptr, IID_PPV_ARGS(&b))) && SUCCEEDED(b->Read(L"FriendlyName", &v, nullptr)) && v.vt == VT_BSTR && wcsstr(v.bstrVal, L"vitastream");
		VariantClear(&v);
		if (it) return mk;
	}
	return nullptr;
}

struct WinCamera : Camera, ISampleGrabberCB {
	Com com; // (first, so it goes last)
	Frames &f;
	ComPtr<IMediaControl> graph;
	ComPtr<ISampleGrabber> grab;
	explicit WinCamera(Frames &x) : f(x) {}
	~WinCamera() // the camera is left clean for the next time
	{
		if (graph) graph->Stop();
		if (grab) grab->SetCallback(nullptr, 1);
	}
	ULONG STDMETHODCALLTYPE AddRef() override { return 2; }
	ULONG STDMETHODCALLTYPE Release() override { return 1; }
	HRESULT STDMETHODCALLTYPE QueryInterface(REFIID i, void **p) override
	{
		if (i == __uuidof(ISampleGrabberCB) || i == IID_IUnknown) { *p = static_cast<ISampleGrabberCB *>(this); return S_OK; }
		*p = nullptr;
		return E_NOINTERFACE;
	}
	HRESULT STDMETHODCALLTYPE SampleCB(double, IMediaSample *) override { return S_OK; }
	HRESULT STDMETHODCALLTYPE BufferCB(double, BYTE *p, long n) override { f.push(p, (size_t)n); return S_OK; }

	bool start()
	{
		ComPtr<IMoniker> mk = vita_camera();
		if (!mk) return false;
		ComPtr<IBaseFilter> cam, gr, nl;
		CK(mk->BindToObject(nullptr, nullptr, IID_PPV_ARGS(&cam)));
		ComPtr<IGraphBuilder> g;
		CK(CoCreateInstance(CLSID_FilterGraph, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&g)));
		ComPtr<ICaptureGraphBuilder2> cb;
		CK(CoCreateInstance(CLSID_CaptureGraphBuilder2, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&cb)));
		CK(cb->SetFiltergraph(g.Get()));
		CK(g->AddFilter(cam.Get(), L"cam"));
		ComPtr<IAMStreamConfig> sc;
		CK(cb->FindInterface(&PIN_CATEGORY_CAPTURE, &MEDIATYPE_Video, cam.Get(), IID_PPV_ARGS(&sc)));
		int cnt = 0, sz = 0;
		CK(sc->GetNumberOfCapabilities(&cnt, &sz));
		std::vector<BYTE> caps(sz);
		bool set = false;
		for (int pass = f.W == 960 && f.H == 544 ? 0 : 1; pass < 2 && !set; pass++) for (int i = 0; i < cnt && !set; i++) { // the light format first
			AM_MEDIA_TYPE *t = nullptr;
			if (FAILED(sc->GetStreamCaps(i, &t, caps.data()))) continue;
			if (t->subtype == NV12 && t->formattype == FORMAT_VideoInfo) {
				auto *v = (VIDEOINFOHEADER *)t->pbFormat;
				if (v->bmiHeader.biWidth == (pass ? f.W : 800) && abs(v->bmiHeader.biHeight) == f.H) {
					v->AvgTimePerFrame = 166667;
					set = SUCCEEDED(sc->SetFormat(t));
					f.light = set && !pass;
				}
			}
			if (t->cbFormat) CoTaskMemFree(t->pbFormat);
			CoTaskMemFree(t);
		}
		SDL_Log("camera: %s", !set ? "no such size" : f.light ? "light 960x544" : "plain NV12");
		if (!set) return false;
		CK(CoCreateInstance(CLSID_Grab, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&gr)));
		CK(CoCreateInstance(CLSID_Null, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&nl)));
		CK(gr->QueryInterface(__uuidof(ISampleGrabber), (void **)grab.GetAddressOf()));
		AM_MEDIA_TYPE t = {};
		t.majortype = MEDIATYPE_Video; t.subtype = NV12;
		CK(grab->SetMediaType(&t));
		grab->SetBufferSamples(FALSE);
		grab->SetOneShot(FALSE);
		CK(grab->SetCallback(this, 1));
		CK(g->AddFilter(gr.Get(), L"grab"));
		CK(g->AddFilter(nl.Get(), L"null"));
		CK(cb->RenderStream(&PIN_CATEGORY_CAPTURE, &MEDIATYPE_Video, cam.Get(), gr.Get(), nl.Get()));
		ComPtr<IMediaFilter> mf;
		CK(g.As(&mf));
		mf->SetSyncSource(nullptr);
		CK(g.As(&graph));
		HRESULT h = S_OK;
		for (int i = 0; i < 20 && FAILED(h = graph->Run()); i++) { graph->Stop(); Sleep(250); } // (a reader that has just closed can still hold the camera)
		CK(h);
		return true;
	}
};

bool Camera::present() { Com c; return vita_camera() != nullptr; }

std::unique_ptr<Camera> Camera::open(Frames &f)
{
	auto c = std::make_unique<WinCamera>(f);
	if (!c->start()) return nullptr;
	return c;
}
