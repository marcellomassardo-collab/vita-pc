// SecondScreenSetup.exe: everything for the Vita as a second screen of this PC, in one installer.
//   Windows: the SecondScreen program (a Start menu entry that switches it on and off), the virtual monitor
//   (Virtual Display Driver, 960x544) and an entry in "Installed apps" that takes all of it away again.
//   The Vita, when it is on the cable with vitacompanion: the Second Screen app and the vitacompanion that lends it the
//   line (the old plugins are kept as .bak_secondscreen), then a restart of the Vita.
// The files come inside the program (a resource made by tools/pack_setup.py). Runs as administrator (the driver).
//   SecondScreenSetup.exe [/uninstall]
#define UNICODE
#define NOMINMAX
#include "usb.h"
#include "vdd_win.h"
#include <windows.h>
#include <setupapi.h>
#include <newdev.h>
#include <shlobj.h>
#include <shobjidl.h>
#include <objbase.h>
#include <atomic>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <set>
#include <string>
#include <thread>
#include <vector>

#pragma comment(lib, "setupapi.lib")
#pragma comment(lib, "newdev.lib")
#pragma comment(lib, "shell32.lib")
#pragma comment(lib, "ole32.lib")
#pragma comment(lib, "uuid.lib")
#pragma comment(lib, "advapi32.lib")
#pragma comment(lib, "user32.lib")
#pragma comment(lib, "gdi32.lib")

namespace fs = std::filesystem;

static const wchar_t *NAME = L"Vita Second Screen", *VERSION = L"1.3";
static const wchar_t *UNINSTALL_KEY = L"Software\\Microsoft\\Windows\\CurrentVersion\\Uninstall\\VitaSecondScreen";
static const wchar_t *VDD_DIR = L"C:\\VirtualDisplayDriver"; // (the driver reads its settings there)
static const char *HWID = "Root\\MttVDD";
static const GUID DISPLAY_CLASS = {0x4d36e968, 0xe325, 0x11ce, {0xbf, 0xc1, 0x08, 0x00, 0x2b, 0xe1, 0x03, 0x18}};

static bool italian; // (--lang=it; English otherwise)
static const wchar_t *T(const wchar_t *en, const wchar_t *it) { return italian ? it : en; }

// ---- the window: three choices, two buttons, what happens
enum { ID_PROGRAM = 100, ID_MONITOR, ID_VITA, ID_INSTALL, ID_REMOVE, ID_LOG };
static HWND win, log_box, chk_monitor, chk_vita, btn_install, btn_remove;
static const UINT WM_LOG = WM_APP + 1, WM_DONE = WM_APP + 2;
static std::atomic<bool> busy{false};

static void say(const std::wstring &s)
{
	auto *p = new std::wstring(s + L"\r\n");
	PostMessageW(win, WM_LOG, 0, (LPARAM)p);
}
static std::wstring wide(const std::string &s)
{
	int n = MultiByteToWideChar(CP_UTF8, 0, s.c_str(), (int)s.size(), nullptr, 0);
	std::wstring w(n, 0);
	MultiByteToWideChar(CP_UTF8, 0, s.c_str(), (int)s.size(), &w[0], n);
	return w;
}
static std::string narrow(const std::wstring &w)
{
	int n = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), (int)w.size(), nullptr, 0, nullptr, nullptr);
	std::string s(n, 0);
	WideCharToMultiByte(CP_UTF8, 0, w.c_str(), (int)w.size(), &s[0], n, nullptr, nullptr);
	return s;
}

static fs::path known(REFKNOWNFOLDERID id)
{
	PWSTR p = nullptr;
	fs::path r;
	if (SUCCEEDED(SHGetKnownFolderPath(id, 0, nullptr, &p))) r = p;
	CoTaskMemFree(p);
	return r;
}
static fs::path install_dir() { return known(FOLDERID_ProgramFiles) / NAME; }
static fs::path shortcut() { return known(FOLDERID_CommonPrograms) / (std::wstring(NAME) + L".lnk"); }

// ---- the files inside: 'VSSP', u32 count, then u16 name length, name, u32 size, bytes
struct Item { std::string name; const uint8_t *data; uint32_t size; };
static std::vector<Item> payload()
{
	std::vector<Item> v;
	HRSRC r = FindResourceW(nullptr, L"PAYLOAD", RT_RCDATA);
	if (!r) return v;
	const uint8_t *p = (const uint8_t *)LockResource(LoadResource(nullptr, r)), *end = p + SizeofResource(nullptr, r);
	if (end - p < 8 || memcmp(p, "VSSP", 4)) return v;
	uint32_t n; memcpy(&n, p + 4, 4); p += 8;
	for (uint32_t i = 0; i < n && p + 2 <= end; i++) {
		uint16_t l; memcpy(&l, p, 2); p += 2;
		if (p + l + 4 > end) break;
		std::string name((const char *)p, l); p += l;
		uint32_t s; memcpy(&s, p, 4); p += 4;
		if (p + s > end) break;
		v.push_back({name, p, s});
		p += s;
	}
	return v;
}

static bool write_file(const fs::path &f, const void *p, size_t n)
{
	std::error_code e;
	fs::create_directories(f.parent_path(), e);
	std::ofstream o(f, std::ios::binary | std::ios::trunc);
	o.write((const char *)p, n);
	return (bool)o;
}

// ---- the program running from an older install: stopped first (it gives the virtual monitor back)
static void stop_program()
{
	HANDLE e = OpenEventW(EVENT_MODIFY_STATE, FALSE, L"VitaSecondScreenStop");
	if (!e) return;
	SetEvent(e);
	CloseHandle(e);
	Sleep(2500);
}

// ---- the virtual monitor
static std::vector<std::wstring> multi(const wchar_t *p) { std::vector<std::wstring> v; for (; p && *p; p += wcslen(p) + 1) v.push_back(p); return v; }

static int vdd_devices(bool remove)
{
	HDEVINFO set = SetupDiGetClassDevsW(&DISPLAY_CLASS, nullptr, nullptr, 0);
	if (set == INVALID_HANDLE_VALUE) return 0;
	int n = 0;
	SP_DEVINFO_DATA d = {sizeof d};
	for (DWORD i = 0; SetupDiEnumDeviceInfo(set, i, &d); i++) {
		wchar_t buf[1024] = {};
		if (!SetupDiGetDeviceRegistryPropertyW(set, &d, SPDRP_HARDWAREID, nullptr, (BYTE *)buf, sizeof buf - 4, nullptr)) continue;
		for (auto &h : multi(buf))
			if (!_wcsicmp(h.c_str(), wide(HWID).c_str())) {
				n++;
				if (remove) SetupDiCallClassInstaller(DIF_REMOVE, set, &d);
				break;
			}
	}
	SetupDiDestroyDeviceInfoList(set);
	return n;
}

static bool install_monitor(const fs::path &dir)
{
	const fs::path inf = dir / "driver" / "MttVDD.inf";
	// its settings: one monitor of the Vita's size (kept when they are there already: someone may use the driver too)
	fs::path cfg = fs::path(VDD_DIR) / "vdd_settings.xml";
	std::error_code e;
	if (fs::exists(cfg, e)) say(T(L"Monitor settings already there: kept (", L"Impostazioni del monitor già presenti: tenute (") + cfg.wstring() + L")");
	else {
		fs::create_directories(VDD_DIR, e);
		fs::copy_file(dir / "vdd_settings.xml", cfg, e);
		if (e) { say(T(L"Cannot write ", L"Non riesco a scrivere ") + cfg.wstring()); return false; }
	}
	// the driver in Windows' store, then on its device (made when it is not there: what devcon install does)
	wchar_t oem[MAX_PATH] = {};
	if (!SetupCopyOEMInfW(inf.c_str(), nullptr, SPOST_PATH, 0, oem, MAX_PATH, nullptr, nullptr)) {
		say(T(L"The driver is refused by Windows, error ", L"Windows rifiuta il driver, errore ") + std::to_wstring(GetLastError()));
		return false;
	}
	if (!vdd_devices(false)) {
		HDEVINFO set = SetupDiCreateDeviceInfoList(&DISPLAY_CLASS, nullptr);
		SP_DEVINFO_DATA d = {sizeof d};
		const std::wstring id = wide(HWID) + std::wstring(2, L'\0');
		if (!SetupDiCreateDeviceInfoW(set, L"Display", &DISPLAY_CLASS, nullptr, nullptr, DICD_GENERATE_ID, &d) ||
		    !SetupDiSetDeviceRegistryPropertyW(set, &d, SPDRP_HARDWAREID, (const BYTE *)id.c_str(), (DWORD)(id.size() * 2)) ||
		    !SetupDiCallClassInstaller(DIF_REGISTERDEVICE, set, &d)) {
			say(T(L"The virtual monitor device cannot be made, error ", L"Non riesco a creare il dispositivo del monitor, errore ") + std::to_wstring(GetLastError()));
			SetupDiDestroyDeviceInfoList(set);
			return false;
		}
		SetupDiDestroyDeviceInfoList(set);
	}
	BOOL reboot = FALSE;
	if (!UpdateDriverForPlugAndPlayDevicesW(nullptr, wide(HWID).c_str(), inf.c_str(), INSTALLFLAG_FORCE, &reboot)) {
		say(T(L"The driver does not go on the device, error ", L"Il driver non si installa sul dispositivo, errore ") + std::to_wstring(GetLastError()));
		return false;
	}
	// out of the desktop until SecondScreen shows it (the mouse would get lost on it)
	for (int i = 0; i < 50 && vdd::state() < 0; i++) Sleep(200);
	vdd::leave();
	say(T(L"Virtual monitor 960x544 installed (it joins the desktop while the Vita shows it).",
	      L"Monitor virtuale 960x544 installato (entra nel desktop solo mentre la Vita lo mostra)."));
	if (reboot) say(T(L"Windows asks for a restart.", L"Windows chiede un riavvio."));
	return true;
}

static void remove_monitor()
{
	vdd::leave();
	const int n = vdd_devices(true);
	// its package in the driver store (the oem*.inf that is a copy of MttVDD.inf)
	wchar_t windir[MAX_PATH]; GetWindowsDirectoryW(windir, MAX_PATH);
	std::error_code e;
	for (auto &f : fs::directory_iterator(fs::path(windir) / "INF", e)) {
		const std::wstring name = f.path().filename().wstring();
		if (_wcsnicmp(name.c_str(), L"oem", 3) || _wcsicmp(f.path().extension().c_str(), L".inf")) continue;
		std::ifstream i(f.path(), std::ios::binary);
		std::string s((std::istreambuf_iterator<char>(i)), {});
		std::string u16;
		for (char c : std::string("MttVDD.dll")) { u16 += c; u16 += '\0'; }
		if (s.find("MttVDD.dll") != std::string::npos || s.find(u16) != std::string::npos)
			if (SetupUninstallOEMInfW(name.c_str(), SUOI_FORCEDELETE, nullptr)) say(T(L"Driver removed: ", L"Driver tolto: ") + name);
	}
	fs::remove_all(VDD_DIR, e);
	say(n ? T(L"Virtual monitor removed.", L"Monitor virtuale tolto.") : T(L"No virtual monitor was there.", L"Il monitor virtuale non c'era."));
}

// ---- the Start menu entry and the "Installed apps" one
static void make_shortcut(const fs::path &target)
{
	IShellLinkW *l = nullptr;
	if (FAILED(CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&l)))) return;
	l->SetPath(target.c_str());
	l->SetWorkingDirectory(target.parent_path().c_str());
	if (italian) l->SetArguments(L"--lang=it"); // (the program speaks as the setup did)
	l->SetDescription(T(L"The Vita as a second screen: starts it, or stops it when it is on", L"La Vita come secondo schermo: lo accende, o lo spegne se è acceso"));
	IPersistFile *f = nullptr;
	if (SUCCEEDED(l->QueryInterface(IID_PPV_ARGS(&f)))) { f->Save(shortcut().c_str(), TRUE); f->Release(); }
	l->Release();
}

static void register_uninstall(const fs::path &dir)
{
	HKEY k;
	if (RegCreateKeyExW(HKEY_LOCAL_MACHINE, UNINSTALL_KEY, 0, nullptr, 0, KEY_WRITE, nullptr, &k, nullptr) != ERROR_SUCCESS) return;
	auto set = [&](const wchar_t *n, const std::wstring &v) { RegSetValueExW(k, n, 0, REG_SZ, (const BYTE *)v.c_str(), (DWORD)((v.size() + 1) * 2)); };
	const std::wstring setup = (dir / "SecondScreenSetup.exe").wstring();
	set(L"DisplayName", NAME);
	set(L"DisplayVersion", VERSION);
	set(L"Publisher", L"vita-second-screen");
	set(L"InstallLocation", dir.wstring());
	set(L"DisplayIcon", (dir / "SecondScreen.exe").wstring());
	set(L"UninstallString", L"\"" + setup + L"\" /uninstall");
	DWORD one = 1;
	RegSetValueExW(k, L"NoModify", 0, REG_DWORD, (const BYTE *)&one, 4);
	RegSetValueExW(k, L"NoRepair", 0, REG_DWORD, (const BYTE *)&one, 4);
	RegCloseKey(k);
}

// ---- the Vita
static void remove_tree(Vita &v, const std::string &path)
{
	std::vector<Entry> l;
	try { l = v.list(path); } catch (UsbError &) { return; }
	for (auto &e : l) {
		if (e.name == "." || e.name == "..") continue;
		const std::string p = path + "/" + e.name;
		if (e.dir) remove_tree(v, p);
		else try { v.remove(p); } catch (UsbError &) {}
	}
	try { v.remove(path); } catch (UsbError &) {}
}

static bool exists(Vita &v, const std::string &path)
{
	const size_t s = path.rfind('/');
	try {
		for (auto &e : v.list(path.substr(0, s)))
			if (e.name == path.substr(s + 1)) return true;
	} catch (UsbError &) {}
	return false;
}

// A plugin's file is replaced only once the new one is whole on the Vita: with the cable pulled out in the middle the old one
// stays in its place. The plugin found the first time is the copy that is kept (.bak_secondscreen): a second install doesn't write over it
static void replace_plugin(Vita &v, const std::string &local, const std::string &where)
{
	const std::string bak = where + ".bak_secondscreen", fresh = where + ".new", out = where + ".old";
	if (exists(v, fresh)) v.remove(fresh);
	v.put(local, fresh);
	if (exists(v, out)) v.remove(out);
	const bool old = exists(v, where), first = old && !exists(v, bak);
	if (old) v.rename(where, first ? bak : out);
	try { v.rename(fresh, where); }
	catch (...) { if (old) v.rename(first ? bak : out, where); throw; }
	if (old && !first) v.remove(out);
}

static void install_vita(const fs::path &dir)
{
	std::unique_ptr<Vita> v;
	try { v = std::make_unique<Vita>(); }
	catch (std::exception &) {
		say(T(L"Vita not found on the cable: its part is skipped (connect it with vitacompanion on and run this again).",
		      L"Vita non trovata sul cavo: la sua parte è saltata (collegala con vitacompanion attivo e rilancia l'installazione)."));
		return;
	}
	try {
		// the app: its files in a folder of the Vita, then the system makes it an app ("promote")
		const std::string R = "ux0:data/vscr_setup";
		remove_tree(*v, R);
		std::set<std::string> made;
		const fs::path app = dir / "vita" / "app";
		say(T(L"Vita: sending the Second Screen app...", L"Vita: invio l'app Second Screen..."));
		for (auto &f : fs::recursive_directory_iterator(app)) {
			if (!f.is_regular_file()) continue;
			std::string rel = narrow(fs::relative(f.path(), app).wstring());
			for (auto &c : rel) if (c == '\\') c = '/';
			const std::string to = R + "/" + rel, folder = to.substr(0, to.rfind('/'));
			if (!made.count(folder)) { v->make_dir(folder); made.insert(folder); }
			v->put(narrow(f.path().wstring()), to);
		}
		std::string r = v->command("promote " + R);
		while (!r.empty() && (r.back() == '\n' || r.back() == '\r')) r.pop_back();
		say(L"Vita: " + wide(r));
		// vitacompanion: where taiHEN loads it from (ux0:tai/config.txt first, when it is there)
		std::string cfg;
		for (const char *c : {"ux0:tai/config.txt", "ur0:tai/config.txt"}) {
			const fs::path local = fs::temp_directory_path() / "vscr_config.txt";
			try { v->get(c, narrow(local.wstring())); } catch (UsbError &) { continue; }
			std::ifstream i(local, std::ios::binary);
			cfg.assign((std::istreambuf_iterator<char>(i)), {});
			std::error_code e; fs::remove(local, e);
			break;
		}
		int done = 0;
		for (const char *file : {"vitacompanion.suprx", "vitacompanion_kernel.skprx"}) {
			std::string where;
			for (size_t i = 0; i < cfg.size();) {
				size_t e = std::min(cfg.find('\n', i), cfg.size());
				std::string l = cfg.substr(i, e - i);
				i = e + 1;
				while (!l.empty() && (l.back() == '\r' || l.back() == ' ' || l.back() == '\t')) l.pop_back();
				size_t a = l.find_first_not_of(" \t");
				if (a == std::string::npos || l[a] == '#') continue;
				l = l.substr(a);
				if (l.size() >= strlen(file) && !_stricmp(l.c_str() + l.size() - strlen(file), file)) where = l;
			}
			if (where.empty()) { say(T(L"Vita: ", L"Vita: ") + wide(file) + T(L" is not in taiHEN's config.txt: not changed.", L" non è nel config.txt di taiHEN: non toccato.")); continue; }
			replace_plugin(*v, narrow((dir / "vita" / "tai" / file).wstring()), where);
			say(L"Vita: " + wide(where) + T(L" updated (the old one: .bak_secondscreen)", L" aggiornato (il vecchio: .bak_secondscreen)"));
			done++;
		}
		if (done && MessageBoxW(win, T(L"The new vitacompanion works after a restart of the Vita. Restart it now?",
		                               L"Il vitacompanion nuovo funziona dopo un riavvio della Vita. La riavvio adesso?"),
		                        NAME, MB_YESNO | MB_ICONQUESTION) == IDYES) {
			try { v->command("reboot"); } catch (std::exception &) {}
			say(T(L"Vita: restarting.", L"Vita: si riavvia."));
		}
	} catch (std::exception &e) {
		say(T(L"Vita: stopped by an error: ", L"Vita: interrotto da un errore: ") + wide(e.what()));
	}
}

// ---- install and uninstall
static void install(bool monitor, bool vita)
{
	const fs::path dir = install_dir();
	stop_program();
	say(T(L"Copying the files to ", L"Copio i file in ") + dir.wstring());
	bool ok = true;
	auto items = payload();
	if (items.empty()) { say(T(L"This installer has no files inside: it was built badly.", L"Questo installer non ha i file dentro: è fatto male.")); return; }
	for (auto &it : items) {
		std::string n = it.name.rfind("win/", 0) == 0 ? it.name.substr(4) : it.name;
		fs::path f = dir / fs::u8path(n);
		if (!write_file(f, it.data, it.size)) { say(T(L"Cannot write ", L"Non riesco a scrivere ") + f.wstring()); ok = false; }
	}
	wchar_t me[MAX_PATH]; GetModuleFileNameW(nullptr, me, MAX_PATH);
	std::error_code e;
	if (fs::path(me) != dir / "SecondScreenSetup.exe") fs::copy_file(me, dir / "SecondScreenSetup.exe", fs::copy_options::overwrite_existing, e);
	if (!ok) return;
	make_shortcut(dir / "SecondScreen.exe");
	register_uninstall(dir);
	say(T(L"Program installed: Start menu > Vita Second Screen (again to stop it; or START+SELECT on the Vita).",
	      L"Programma installato: menu Start > Vita Second Screen (di nuovo per spegnerlo; oppure START+SELECT sulla Vita)."));
	if (monitor) install_monitor(dir);
	if (vita) install_vita(dir);
	say(T(L"Done.", L"Fatto."));
}

static void uninstall()
{
	const fs::path dir = install_dir();
	stop_program();
	remove_monitor();
	std::error_code e;
	fs::remove(shortcut(), e);
	RegDeleteKeyW(HKEY_LOCAL_MACHINE, UNINSTALL_KEY);
	wchar_t me[MAX_PATH]; GetModuleFileNameW(nullptr, me, MAX_PATH);
	for (auto &f : fs::recursive_directory_iterator(dir, e))
		if (f.is_regular_file() && f.path() != fs::path(me)) fs::remove(f.path(), e);
	fs::remove_all(dir / "driver", e); fs::remove_all(dir / "vita", e);
	if (fs::path(me).parent_path() == dir) { // (this program is still running: gone at the next restart)
		MoveFileExW(me, nullptr, MOVEFILE_DELAY_UNTIL_REBOOT);
		MoveFileExW(dir.c_str(), nullptr, MOVEFILE_DELAY_UNTIL_REBOOT);
	} else fs::remove_all(dir, e);
	say(T(L"Removed from Windows. The Vita keeps its app and vitacompanion (to take away from the Vita itself).",
	      L"Tolto da Windows. La Vita tiene l'app e vitacompanion (da togliere dalla Vita stessa)."));
}

static void run(bool remove)
{
	if (busy.exchange(true)) return;
	const bool monitor = SendMessageW(chk_monitor, BM_GETCHECK, 0, 0) == BST_CHECKED;
	const bool vita = SendMessageW(chk_vita, BM_GETCHECK, 0, 0) == BST_CHECKED;
	EnableWindow(btn_install, FALSE); EnableWindow(btn_remove, FALSE);
	std::thread([=] {
		CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
		if (remove) uninstall(); else install(monitor, vita);
		CoUninitialize();
		PostMessageW(win, WM_DONE, 0, 0);
	}).detach();
}

static LRESULT CALLBACK proc(HWND h, UINT m, WPARAM w, LPARAM l)
{
	switch (m) {
	case WM_COMMAND:
		if (LOWORD(w) == ID_INSTALL) run(false);
		if (LOWORD(w) == ID_REMOVE &&
		    MessageBoxW(h, T(L"Take Vita Second Screen and its virtual monitor away from Windows?", L"Togliere Vita Second Screen e il suo monitor virtuale da Windows?"),
		                NAME, MB_YESNO | MB_ICONQUESTION) == IDYES)
			run(true);
		return 0;
	case WM_LOG: {
		auto *s = (std::wstring *)l;
		const int n = GetWindowTextLengthW(log_box);
		SendMessageW(log_box, EM_SETSEL, n, n);
		SendMessageW(log_box, EM_REPLACESEL, FALSE, (LPARAM)s->c_str());
		delete s;
		return 0;
	}
	case WM_DONE:
		busy = false;
		EnableWindow(btn_install, TRUE); EnableWindow(btn_remove, TRUE);
		return 0;
	case WM_CLOSE:
		if (busy) return 0; // (not in the middle of it)
		break;
	case WM_DESTROY: PostQuitMessage(0); return 0;
	}
	return DefWindowProcW(h, m, w, l);
}

int WINAPI wWinMain(HINSTANCE inst, HINSTANCE, PWSTR cmd, int)
{
	SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
	CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
	const bool remove = cmd && wcsstr(cmd, L"/uninstall");
	italian = cmd && wcsstr(cmd, L"--lang=it");
	WNDCLASSW c = {};
	c.lpfnWndProc = proc; c.hInstance = inst; c.lpszClassName = L"VitaSecondScreenSetup";
	c.hCursor = LoadCursor(nullptr, IDC_ARROW); c.hbrBackground = (HBRUSH)(COLOR_BTNFACE + 1);
	c.hIcon = LoadIconW(inst, L"ICON");
	RegisterClassW(&c);
	const UINT dpi = GetDpiForSystem();
	auto S = [&](int v) { return MulDiv(v, dpi, 96); };
	win = CreateWindowW(c.lpszClassName, (std::wstring(NAME) + L" " + VERSION).c_str(), WS_OVERLAPPED | WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX,
	                    CW_USEDEFAULT, CW_USEDEFAULT, S(560), S(470), nullptr, nullptr, inst, nullptr);
	NONCLIENTMETRICSW ncm = {sizeof ncm};
	SystemParametersInfoForDpi(SPI_GETNONCLIENTMETRICS, sizeof ncm, &ncm, 0, dpi);
	HFONT font = CreateFontIndirectW(&ncm.lfMessageFont);
	auto add = [&](const wchar_t *cls, const wchar_t *text, DWORD style, int x, int y, int w, int h, int id) {
		HWND k = CreateWindowW(cls, text, WS_CHILD | WS_VISIBLE | style, S(x), S(y), S(w), S(h), win, (HMENU)(INT_PTR)id, inst, nullptr);
		SendMessageW(k, WM_SETFONT, (WPARAM)font, TRUE);
		return k;
	};
	add(L"STATIC", T(L"The PS Vita as a second screen of this PC, over the USB cable (vitacompanion).",
	                 L"La PS Vita come secondo schermo di questo PC, col cavo USB (vitacompanion)."), 0, 16, 12, 520, 20, 0);
	HWND p = add(L"BUTTON", T(L"The SecondScreen program (Start menu)", L"Il programma SecondScreen (menu Start)"), BS_AUTOCHECKBOX, 16, 40, 520, 22, ID_PROGRAM);
	SendMessageW(p, BM_SETCHECK, BST_CHECKED, 0); EnableWindow(p, FALSE);
	chk_monitor = add(L"BUTTON", T(L"A virtual monitor 960x544 (the Vita as one more screen, not a copy of one)",
	                               L"Un monitor virtuale 960x544 (la Vita come schermo in più, non copia di un altro)"), BS_AUTOCHECKBOX, 16, 64, 520, 22, ID_MONITOR);
	chk_vita = add(L"BUTTON", T(L"On the Vita, if it is on the cable: the app and the new vitacompanion",
	                            L"Sulla Vita, se è sul cavo: l'app e il vitacompanion nuovo"), BS_AUTOCHECKBOX, 16, 88, 520, 22, ID_VITA);
	SendMessageW(chk_monitor, BM_SETCHECK, BST_CHECKED, 0);
	SendMessageW(chk_vita, BM_SETCHECK, BST_CHECKED, 0);
	btn_install = add(L"BUTTON", T(L"Install", L"Installa"), BS_DEFPUSHBUTTON, 16, 120, 120, 30, ID_INSTALL);
	btn_remove = add(L"BUTTON", T(L"Uninstall", L"Disinstalla"), 0, 146, 120, 120, 30, ID_REMOVE);
	log_box = add(L"EDIT", L"", WS_BORDER | WS_VSCROLL | ES_MULTILINE | ES_READONLY | ES_AUTOVSCROLL, 16, 162, 512, 250, ID_LOG);
	ShowWindow(win, SW_SHOW);
	if (remove) PostMessageW(win, WM_COMMAND, ID_REMOVE, 0);
	MSG msg;
	while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
		if (IsDialogMessageW(win, &msg)) continue;
		TranslateMessage(&msg);
		DispatchMessageW(&msg);
	}
	CoUninitialize();
	return 0;
}
