// Vita on the PC: the panel with the buttons. The Vita's screen is in viewer*.cpp, the cable in usb.cpp.
#include "place.h"
#include "camera.h"
#include "controls.h"
#include "recorder.h"
#include "sound.h"
#include "text.h"
#include "usb.h"
#include "viewer.h"
#include <SDL3/SDL.h>
#include <SDL3/SDL_main.h>
#include <backends/imgui_impl_sdl3.h>
#include <backends/imgui_impl_sdlrenderer3.h>
#include <imgui.h>
#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <ctime>
#include <filesystem>

namespace fs = std::filesystem;
static const char *SIZES[] = {"Sharp (960x544)", "Smooth (864x488)", "Light (480x272)"};
static const int SIZE_W[] = {960, 864, 480}, SIZE_H[] = {544, 488, 272};

#ifdef __APPLE__
static const uint64_t FIRST_PICTURE = 60000; // (the first time the Mac asks whether the program may use the camera)
#else
static const uint64_t FIRST_PICTURE = 12000;
#endif

static std::string captures() // beside the program on Windows, with the pictures elsewhere
{
	const char *base = SDL_GetBasePath();
	std::string d = base ? base : "";
	std::error_code e;
#ifdef _WIN32
	d += fs::is_directory(fs::u8path(d + "catture"), e) ? "catture" : "captures";
	fs::create_directories(fs::u8path(d), e);
	if (fs::is_directory(fs::u8path(d), e)) return d; // (where the program may not write, such as Program Files: with the pictures)
#endif
	const char *pictures = SDL_GetUserFolder(SDL_FOLDER_PICTURES);
	d = pictures ? std::string(pictures) + "Vita" : d + "captures";
	fs::create_directories(fs::u8path(d), e);
	return d;
}

static std::string new_file(const char *ext)
{
	char b[64];
	time_t t = time(nullptr);
	strftime(b, sizeof b, "/vita_%Y%m%d_%H%M%S.", localtime(&t));
	const std::string name = captures() + b;
	std::error_code e;
	std::string f = name + ext;
	for (int n = 2; fs::exists(fs::u8path(f), e); n++) f = name.substr(0, name.size() - 1) + "_" + std::to_string(n) + "." + ext; // (two in the same second)
	return f;
}

static std::string base(const std::string &p) { return fs::u8path(p).filename().u8string(); }

// The camera lives on its own thread: opening it can take seconds.
class Eye {
public:
	explicit Eye(Frames &f) : t([this, &f] {
		auto c = Camera::open(f);
		state = c ? 1 : -1;
		std::unique_lock<std::mutex> l(mx);
		cv.wait(l, [this] { return end; });
	}) {}
	~Eye() { { std::lock_guard<std::mutex> l(mx); end = true; } cv.notify_all(); t.join(); }
	std::atomic<int> state{0}; // 1 open, -1 it does not open
private:
	std::mutex mx;
	std::condition_variable cv;
	bool end = false;
	std::thread t;
};

class App {
public:
	App(SDL_Window *w) : window(w), controls(line, [this](std::string s) { say(s); }) {}
	~App() { quit(); }

	void say(const std::string &s) { { std::lock_guard<std::mutex> l(ms); status = s; } SDL_Event e = {}; e.type = SDL_EVENT_USER; SDL_PushEvent(&e); }
	template <class... A> void sayf(const char *f, A... a) { char b[700]; SDL_snprintf(b, sizeof b, tr(f), a...); say(b); }

	bool job(std::function<void()> f) // one slow thing at a time, away from the window
	{
		if (busy) { say(tr("One moment, still working...")); return false; }
		if (worker.joinable()) worker.join();
		busy = true;
		worker = std::thread([this, f] {
			try { f(); } catch (std::exception &e) { sayf("Error: %s", e.what()); }
			busy = false;
		});
		return true;
	}
	void cmd(const std::string &c, const char *done = nullptr) { job([=] { std::string r = line.cmd(c); say(done ? tr(done) : r); }); }

	bool showing() const { return view && view->alive(); }
	enum Then { NOTHING, RECORD, PHOTO_AND_CLOSE };
	void show(Then next = NOTHING)
	{
		if (showing() || view) return;
		job([=] {
			if (!Camera::present()) {
				say(tr("Starting the Vita video..."));
				if (Port::find().empty()) throw UsbError(tr("The Vita is not there: plug in the cable and turn it on (wait 20 seconds after it starts)."));
				line.cmd("usb video");
				line.close();
				int i = 0;
				while (!Camera::present()) { if (done) return; if (++i > 50) throw UsbError(tr("The video does not start. Restart the Vita and try again.")); SDL_Delay(500); }
				SDL_Delay(1000);
			}
			then = next;
			wanted = true; // (windows are made on the main thread)
		});
	}
	void open_screen()
	{
		frames = std::make_unique<Frames>(SIZE_W[size], SIZE_H[size]);
		view = Viewer::open(*frames, opt);
		if (!view) { say(tr("The screen window does not open")); frames.reset(); return; }
		eye = std::make_unique<Eye>(*frames);
		opened = moved = SDL_GetTicks();
		counted = 0; stopped = back = false;
		controls.window(view.get());
		sound.volume(level());
		if (level()) sound.open();
		// the Vita's own screen goes dark while it is shown here (OLED); "Vita screen on" lights it, closing the window too
		dim = !dark; // (keep_going does it, as soon as the line is free)
		say(tr("F11 full screen, F2 photo, F3 record, Esc closes. Arrows, X C S D, Q E, 1 3, Enter = buttons; mouse = touch."));
	}
	void close_screen()
	{
		if (!view) return;
		recorder.stop();
		if (recorder.busy()) { view->close(); return; } // (it still needs the pictures; next turn)
		controls.window(nullptr);
		sound.close();
		eye.reset(); // the camera first: it wakes the window
		view.reset();
		frames.reset();
		dim = false;
		relight = !chosen_dark; // (turned off with the button: it stays off until the other button, or until the program ends)
	}
	void watch() // at every turn of the main loop
	{
		if (wanted.exchange(false)) open_screen();
		if (view) {
			view->tick();
			if (view->photo.exchange(false)) photo();
			if (view->record.exchange(false)) record();
			if (frames->count && then) {
				Then n = then.exchange(NOTHING);
				if (n == RECORD) record();
				if (n == PHOTO_AND_CLOSE) { photo(); view->close(); }
			}
			keep_going();
			if (eye && eye->state < 0 && !stopped && view->alive()) { say(tr("The camera does not open: is another program using it?")); view->close(); }
			else if (!frames->count && view->alive() && SDL_GetTicks() - opened > FIRST_PICTURE) { say(tr("No picture from the Vita: press Restart and try again")); view->close(); }
			if (view->alive() && !marking && SDL_GetTicks() - marked > 2000) { // the emulators see the window is open, and send their picture 1:1
				marked = SDL_GetTicks();
				if (marker.joinable()) marker.join();
				marking = true;
				marker = std::thread([this] { try { line.mark(MARK_FILE); } catch (std::exception &) {} marking = false; });
			}
			if (!view->alive()) close_screen();
		}
		if (relight && !view && !busy) { relight = false; if (dark) job([this] { light_up(); }); } // (once a "panel off" still on its way has arrived)
	}
	// The pictures stopped (the Vita restarted, slept or lost its cable): the window waits for them and takes them up again.
	void keep_going()
	{
		const uint64_t now = SDL_GetTicks();
		if (frames->count != counted) {
			counted = frames->count; moved = now;
			if (stopped) {
				stopped = false;
				view->title("Vita Screen");
				say(tr("The picture is back"));
				SDL_Log("the picture is back");
				if (level() || recorder.recording()) { sound.close(); sound.open(); }
				if (dark.exchange(false)) dim = true; // (a Vita that restarted has its screen on)
			}
		}
		if (dim && !busy) { dim = false; job([=] { if (line.cmd("panel off").find("Unknown") == std::string::npos) dark = true; }); }
		if (!counted || !view->alive()) return;
		if (!stopped && now - moved > 4000) {
			stopped = true; back = false; tried = 0;
			eye.reset();
			view->title(tr("Vita Screen - waiting for the Vita"));
			say(tr("The picture stopped: waiting for the Vita"));
			SDL_Log("the picture stopped");
		}
		if (!stopped) return;
		if (eye && (eye->state < 0 || now - reopened > 12000)) eye.reset();
		if (eye) return;
		if (back.exchange(false)) { eye = std::make_unique<Eye>(*frames); reopened = now; return; }
		if (busy || (tried && now - tried < 3000)) return;
		tried = now;
		job([=] {
			if (Camera::present()) { back = true; return; }
			if (SDL_GetTicks() - asked_video < 15000 || Port::find().empty()) return; // (the camera takes seconds to appear)
			try { line.cmd("usb video"); asked_video = SDL_GetTicks(); } catch (std::exception &) {}
			line.close();
		});
	}
	void photo()
	{
		uint64_t seen = 0;
		auto b = std::make_shared<std::vector<uint8_t>>();
		if (!frames || !frames->copy(seen, *b, 0)) return;
		int W = frames->W, H = frames->H;
		if (camera.joinable()) camera.join();
		camera = std::thread([=] {
			std::vector<uint8_t> rgb;
			to_rgb(b->data(), W, H, rgb);
			std::string f = new_file("png");
			SDL_Surface *s = SDL_CreateSurfaceFrom(W, H, SDL_PIXELFORMAT_RGB24, rgb.data(), W * 3);
			if (s && SDL_SavePNG(s, f.c_str())) sayf("Photo: %s", base(f).c_str()); else sayf("Error: %s", SDL_GetError());
			SDL_DestroySurface(s);
		});
	}
	void record()
	{
		if (recorder.recording()) recorder.stop();
		else if (frames) recorder.start(*frames, sound, new_file("mp4"), [this](std::string s) { say(s); });
	}
	int level() const { return mute ? 0 : volume; }
	void set_volume() { sound.volume(level()); if (level() && showing()) sound.open(); }

	// Only the panel goes dark and the game goes on; 'screen off' (an older vitacompanion) also locks the Vita and stops the game.
	void panel(bool lit)
	{
		chosen_dark = !lit;
		job([=] {
			if (lit) { line.cmd("panel on"); line.cmd("screen on"); dark = false; say(tr("Vita screen on again")); }
			else if (line.cmd("panel off").find("Unknown") != std::string::npos) { line.cmd("screen off"); say(tr("Screen off, but the game stops: update vitacompanion")); }
			else { dark = true; say(tr("Vita screen off, the game goes on")); }
		});
	}
	void light_up() // the Vita's own screen back on, when it is no longer shown here
	{
		for (int i = 0; i < 4 && dark; i++) try { line.cmd("panel on"); dark = false; SDL_Log("the Vita's screen is on again"); } catch (std::exception &) { SDL_Delay(400); }
	}
	void unlock() // the lock screen: PS button, then the top right corner is dragged towards the middle
	{
		job([=] {
			line.cmd("press ps"); SDL_Delay(200); line.cmd("release ps"); SDL_Delay(1000);
			const int x0 = 1805, y0 = 109, x1 = 864, y1 = 653;
			for (int i = 0; i <= 12; i++) {
				line.cmd("press front-touch 0 " + std::to_string(x0 + (x1 - x0) * i / 12) + " " + std::to_string(y0 + (y1 - y0) * i / 12));
				SDL_Delay(i ? 30 : 80);
			}
			SDL_Delay(80); line.cmd("release front-touch 0");
			say(tr("Vita unlocked"));
		});
	}
	void restart() { if (view) view->close(); then = NOTHING; chosen_dark = false; job([=] { line.cmd("reboot"); line.close(); dark = false; say(tr("The Vita is restarting")); }); }

	void transfer(const std::function<void(Vita &)> &f)
	{
		controls.paused = true; // lets go of the buttons first
		SDL_Delay(60);
		try { line.use(f); } catch (...) { controls.paused = false; throw; }
		controls.paused = false;
	}
	void send(const std::vector<std::string> &files, std::string to)
	{
		int n = 0;
		while (to.size() > 1 && to.back() == '/') to.pop_back();
		transfer([&](Vita &v) {
			v.make_dir(to);
			auto one = [&](const fs::path &p, const std::string &d) { sayf("Sending %s", p.filename().u8string().c_str()); v.put(p.u8string(), d + "/" + p.filename().u8string()); n++; };
			for (auto &f : files) {
				fs::path p = fs::u8path(f);
				if (!fs::is_directory(p)) { one(p, to); continue; }
				std::string top = to + "/" + p.filename().u8string();
				v.make_dir(top);
				for (auto &x : fs::recursive_directory_iterator(p)) {
					std::string r = top + "/" + fs::relative(x.path(), p).generic_u8string();
					if (x.is_directory()) v.make_dir(r); else one(x.path(), r.substr(0, r.rfind('/')));
				}
			}
		});
		sayf("%d files sent to %s", n, to.c_str());
	}
	void fetch(std::string from)
	{
		int n = 0;
		while (from.size() > 1 && from.back() == '/') from.pop_back();
		std::string out = captures();
		transfer([&](Vita &v) {
			std::function<void(const std::string &, const std::string &)> down = [&](const std::string &q, const std::string &l) {
				if (!v.is_dir(q)) { sayf("Getting %s", base(l).c_str()); v.get(q, l); n++; return; }
				fs::create_directories(fs::u8path(l));
				for (auto &e : v.list(q)) if (e.name != "." && e.name != ".." && e.name.find_first_of("/\\") == std::string::npos) down(q + (q.back() == ':' ? "" : "/") + e.name, l + "/" + e.name);
			};
			size_t k = from.find_last_of("/:", from.size() - 2);
			std::string name = k == std::string::npos ? from : from.substr(k + 1);
			std::replace(name.begin(), name.end(), ':', '_');
			down(from, out + "/" + name);
		});
		sayf("%d files saved in the captures folder", n);
	}
	void picked(const std::vector<std::string> &f) { std::lock_guard<std::mutex> l(ms); chosen = f; }

	// The window is gone: a Vita that has stopped answering must not keep the program (and the cable) for minutes. A copy that goes on is waited for.
	static void leave_anyway()
	{
		std::thread([] {
			const uint64_t from = SDL_GetTicks();
			while (SDL_GetTicks() - std::max<uint64_t>(from, usb_moved) < 8000) SDL_Delay(200);
			std::_Exit(0);
		}).detach();
	}
	void quit()
	{
		if (done) return;
		done = true;
		recorder.stop();
		if (view) view->close();
		while (recorder.busy()) SDL_Delay(10);
		leave_anyway();
		if (worker.joinable()) worker.join();
		if (camera.joinable()) camera.join();
		if (marker.joinable()) marker.join();
		close_screen();
		light_up();
	}
	void event(const SDL_Event &e) { if (view) view->event(e); }
	float draw(); // returns the height it needs

	ViewOptions opt;
	std::atomic<bool> busy{false};
	Line line;
	bool asked_quit = false;
	std::string text() { std::lock_guard<std::mutex> l(ms); return status; }
private:
	SDL_Window *window;
	std::mutex ms;
	std::string status = tr("Ready");
	std::vector<std::string> chosen, sending;
	std::thread worker, camera, marker;
	std::atomic<bool> marking{false};
	uint64_t marked = 0;
	std::unique_ptr<Frames> frames;
	std::unique_ptr<Viewer> view;
	std::unique_ptr<Eye> eye;
	Sound sound;
	Recorder recorder;
	std::atomic<bool> wanted{false}, dark{false};
	bool chosen_dark = false; // the button turned the Vita's screen off
	std::atomic<Then> then{NOTHING};
	bool relight = false;
	std::atomic<bool> done{false};
	uint64_t opened = 0, counted = 0, moved = 0, tried = 0, reopened = 0;
	std::atomic<uint64_t> asked_video{0};
	std::atomic<bool> back{false};
	bool stopped = false, dim = false;
	int size = 0, volume = 100;
	bool mute = true, two = false; // (it starts silent)
	char to[460] = "ux0:data/from_pc", from[460] = "ux0:picture/SCREENSHOT";
	Controls controls; // (last: its thread uses the rest)
};

static void SDLCALL files_picked(void *me, const char *const *f, int)
{
	std::vector<std::string> v;
	for (; f && *f; f++) v.push_back(*f);
	if (!v.empty()) ((App *)me)->picked(v);
}

float App::draw()
{
	const float em = ImGui::GetFontSize(), wide = ImGui::GetContentRegionAvail().x, gap = ImGui::GetStyle().ItemSpacing.x, half = (wide - gap) / 2;
	const ImVec2 big(half, em * 2.5f);
	auto button = [&](const char *t, bool left) { bool b = ImGui::Button(tr(t), big); if (left) ImGui::SameLine(); return b; };
	const ImVec4 red(.54f, .14f, .2f, 1);
	bool rec = recorder.recording();

	if (button(showing() ? "Close the screen" : "Show the Vita", true)) { if (showing()) view->close(); else show(); }
	if (rec) ImGui::PushStyleColor(ImGuiCol_Button, red);
	if (button(rec ? "Stop recording" : "Record", false)) { if (showing() || rec) record(); else show(RECORD); }
	if (rec) ImGui::PopStyleColor();
	if (button("Photo", true)) { if (showing()) photo(); else show(PHOTO_AND_CLOSE); }
	if (button("Open the folder", false)) {
		std::string p = captures();
		std::replace(p.begin(), p.end(), '\\', '/');
		std::string u = p[0] == '/' ? "file://" : "file:///";
		for (unsigned char c : p) if (SDL_isalnum(c) || strchr("/:._-~", c)) u += (char)c; else { char x[4]; SDL_snprintf(x, sizeof x, "%%%02X", c); u += x; }
		SDL_OpenURL(u.c_str());
	}
	if (button("Send files to the Vita", true)) SDL_ShowOpenFileDialog(files_picked, this, window, nullptr, 0, nullptr, true);
	if (button("Get files from the Vita", false)) ImGui::OpenPopup("get");
	if (button("Vita screen off", true)) panel(false);
	if (button("Vita screen on", false)) panel(true);
	if (button("Unlock the Vita", true)) unlock();
	if (button("Restart the Vita", false)) ImGui::OpenPopup("restart");

	ImGui::Spacing();
	ImGui::SetNextItemWidth(half);
	if (ImGui::BeginCombo("##size", tr(SIZES[size]))) {
		for (int i = 0; i < 3; i++) if (ImGui::Selectable(tr(SIZES[i]), i == size)) size = i;
		ImGui::EndCombo();
	}
	auto second = [&] { ImGui::SameLine(wide / 2 + gap + em * .6f); };
#ifdef _WIN32
	second();
	if (ImGui::Checkbox(tr("RTX (sharpness + HDR)"), &opt.rtx) && view) view->rtx(opt.rtx);
#endif
	ImGui::SetNextItemWidth(half);
	if (ImGui::SliderInt("##volume", &volume, 0, 100, "Volume %d")) set_volume();
	second();
	if (ImGui::Checkbox(tr("Mute"), &mute)) set_volume();
	if (ImGui::Checkbox(tr("2 players"), &two)) controls.two = two;
	ImGui::SetItemTooltip("Xbox = 1, DualSense = 2");
	second();
	if (ImGui::Checkbox(tr("Always on top"), &opt.top) && view) view->top(opt.top);
	if (ImGui::Checkbox("V-Sync", &opt.vsync) && view) view->vsync(opt.vsync);
	second();
	if (ImGui::Button(tr("Quit"), ImVec2(half - em * .6f, 0))) asked_quit = true;
	ImGui::Spacing();
	ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(.73f, .78f, .9f, 1));
	ImGui::TextWrapped("%s", text().c_str());
	ImGui::PopStyleColor();
	float need = ImGui::GetCursorPosY();

	{ std::lock_guard<std::mutex> l(ms); if (!chosen.empty()) { sending.swap(chosen); chosen.clear(); ImGui::OpenPopup("send"); } }
	const ImGuiWindowFlags flags = ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoMove;
	auto ask = [&](const char *id, const char *question, char *value, size_t n, const char *yes) {
		bool ok = false;
		ImGui::SetNextWindowPos(ImGui::GetMainViewport()->GetCenter(), ImGuiCond_Always, ImVec2(.5f, .5f));
		if (!ImGui::BeginPopupModal(id, nullptr, flags)) return false;
		ImGui::TextUnformatted(tr(question));
		if (value) {
			ImGui::SetNextItemWidth(wide * .8f);
			if (ImGui::IsWindowAppearing()) ImGui::SetKeyboardFocusHere();
			ok = ImGui::InputText("##value", value, n, ImGuiInputTextFlags_EnterReturnsTrue);
		}
		ImGui::Spacing();
		ok |= ImGui::Button(tr(yes), ImVec2(em * 7, em * 2));
		ImGui::SameLine();
		if (ok || ImGui::Button(tr("Cancel"), ImVec2(em * 7, em * 2)) || ImGui::IsKeyPressed(ImGuiKey_Escape)) ImGui::CloseCurrentPopup();
		ImGui::EndPopup();
		return ok && (!value || *value);
	};
	if (ask("send", "Folder on the Vita:", to, sizeof to, "Send")) { auto f = sending; std::string d = to; job([=] { send(f, d); }); }
	if (ask("get", "File or folder on the Vita:", from, sizeof from, "Get")) { std::string p = from; job([=] { fetch(p); }); }
	if (ask("restart", "Restart the Vita?", nullptr, 0, "Restart")) restart();
	return need;
}

static void look(float scale)
{
	ImGuiStyle &s = ImGui::GetStyle();
	s = ImGuiStyle();
	ImGui::StyleColorsDark();
	s.WindowPadding = ImVec2(14, 12); s.FramePadding = ImVec2(8, 5); s.ItemSpacing = ImVec2(10, 9);
	s.FrameRounding = s.PopupRounding = s.GrabRounding = 4; s.WindowBorderSize = 0;
	s.ScaleAllSizes(scale);
	s.FontSizeBase = 17; s.FontScaleDpi = scale;
	auto c = [](int r, int g, int b) { return ImVec4(r / 255.f, g / 255.f, b / 255.f, 1); };
	ImVec4 *k = s.Colors;
	k[ImGuiCol_WindowBg] = k[ImGuiCol_PopupBg] = c(22, 33, 58);
	k[ImGuiCol_Button] = k[ImGuiCol_FrameBg] = k[ImGuiCol_Header] = c(36, 65, 110);
	k[ImGuiCol_ButtonHovered] = k[ImGuiCol_FrameBgHovered] = k[ImGuiCol_HeaderHovered] = c(45, 80, 134);
	k[ImGuiCol_ButtonActive] = k[ImGuiCol_FrameBgActive] = k[ImGuiCol_HeaderActive] = c(53, 96, 159);
	k[ImGuiCol_SliderGrab] = k[ImGuiCol_SliderGrabActive] = c(110, 155, 225);
	k[ImGuiCol_CheckMark] = k[ImGuiCol_Text] = c(255, 255, 255);
}

static void font()
{
	static const char *F[] = {
#ifdef _WIN32
		"C:/Windows/Fonts/segoeui.ttf", "C:/Windows/Fonts/arial.ttf",
#elif defined(__APPLE__)
		"/System/Library/Fonts/SFNS.ttf", "/System/Library/Fonts/Supplemental/Arial.ttf", "/System/Library/Fonts/Helvetica.ttc",
#else
		"/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf", "/usr/share/fonts/dejavu-sans-fonts/DejaVuSans.ttf", "/usr/share/fonts/TTF/DejaVuSans.ttf", "/usr/share/fonts/truetype/liberation/LiberationSans-Regular.ttf", "/usr/share/fonts/noto/NotoSans-Regular.ttf", "/usr/share/fonts/google-noto/NotoSans-Regular.ttf",
#endif
	};
	for (const char *f : F) if (SDL_GetPathInfo(f, nullptr) && ImGui::GetIO().Fonts->AddFontFromFileTTF(f)) return;
	ImGui::GetIO().Fonts->AddFontDefaultVector();
}


int main(int argc, char **argv)
{
	SDL_SetHint(SDL_HINT_JOYSTICK_ALLOW_BACKGROUND_EVENTS, "1"); // the screen window may not be SDL's: Controls looks at which window is in front
	SDL_SetHint(SDL_HINT_JOYSTICK_THREAD, "1");
	SDL_SetHint(SDL_HINT_JOYSTICK_ENHANCED_REPORTS, "1"); // the DualSense's touchpad over Bluetooth too
	SDL_SetHint(SDL_HINT_AUDIO_DEVICE_SAMPLE_FRAMES, "256");
	SDL_SetHint(SDL_HINT_VIDEO_ALLOW_SCREENSAVER, "0");
	SDL_SetAppMetadata("Vita Screen", VITA_VERSION, "io.github.marcellomassardo-collab.vita-pc");
	SDL_InitFlags what = SDL_INIT_VIDEO | SDL_INIT_GAMEPAD | SDL_INIT_AUDIO;
#ifdef VITA_SDL_CAMERA
	what |= SDL_INIT_CAMERA;
#endif
	if (!SDL_Init(SDL_INIT_VIDEO)) { SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, "Vita Screen", SDL_GetError(), nullptr); return 1; }
	SDL_InitSubSystem(what); // (it runs without sound or pads too)

	ViewOptions opt;
	std::vector<std::string> files;
	const char *language = SDL_getenv("VITA_LANG"), *screen = SDL_getenv("VITA_SCREEN");
	if (screen) opt.monitor = SDL_atoi(screen);
	bool at_once = false;
	for (int i = 1; i < argc; i++) {
		std::string a = argv[i];
		if (a == "--show") at_once = true;
		else if (a == "--stats") opt.stats = true;
		else if (a == "--top") opt.top = true;
		else if (!a.compare(0, 7, "--lang=")) language = argv[i] + 7;
		else if (!a.compare(0, 10, "--monitor=")) opt.monitor = SDL_atoi(argv[i] + 10);
		else if (a.compare(0, 2, "--") && a.compare(0, 4, "-psn")) files.push_back(a);
	}
	text_init(language);

	float scale = SDL_GetDisplayContentScale(SDL_GetPrimaryDisplay());
	if (scale <= 0) scale = 1;
	SDL_Window *w = SDL_CreateWindow("Vita Screen", (int)(440 * scale), (int)(540 * scale), SDL_WINDOW_HIGH_PIXEL_DENSITY | SDL_WINDOW_HIDDEN);
	SDL_Renderer *r = w ? SDL_CreateRenderer(w, nullptr) : nullptr;
	if (!r) { SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_ERROR, "Vita Screen", SDL_GetError(), nullptr); return 1; }
	SDL_SetRenderVSync(r, 0); // (it is drawn only when something happens, and must not hold the Vita's screen)
	ImGui::CreateContext();
	ImGui::GetIO().IniFilename = nullptr;
	font();
	look(scale);
	ImGui_ImplSDL3_InitForSDLRenderer(w, r);
	ImGui_ImplSDLRenderer3_Init(r);

	int code = 0;
	{
		App app(w);
		app.opt = opt;
		if (!files.empty()) { // files dropped on the program's icon: sent at once
			std::string error;
			app.job([&] { try { app.send(files, "ux0:data/from_pc"); } catch (std::exception &e) { error = e.what(); } });
			while (app.busy) { SDL_PumpEvents(); SDL_Delay(20); }
			SDL_ShowSimpleMessageBox(error.empty() ? SDL_MESSAGEBOX_INFORMATION : SDL_MESSAGEBOX_ERROR, "Vita Screen", (error.empty() ? app.text() : error).c_str(), nullptr);
			code = !error.empty();
		} else {
			Place at; // (only where it is: its height goes by what it shows)
			if (place_read("panel", at) && place_seen(at)) SDL_SetWindowPosition(w, at.x, at.y);
			SDL_ShowWindow(w);
			SDL_SyncWindow(w);
			at = place_of(w);
			if (at_once) app.show();
			int redraw = 3, height = 0;
			uint64_t drawn = 0;
			std::vector<std::string> dropped;
			while (!app.asked_quit) {
				SDL_Event e;
				bool any = SDL_WaitEventTimeout(&e, 100);
				for (; any; any = SDL_PollEvent(&e)) {
					if (e.type >= SDL_EVENT_USER && e.type != SDL_EVENT_USER) continue; // (a picture: the window's own event)
					ImGui_ImplSDL3_ProcessEvent(&e);
					app.event(e);
					redraw = 3;
					if (e.type == SDL_EVENT_QUIT || (e.type == SDL_EVENT_WINDOW_CLOSE_REQUESTED && e.window.windowID == SDL_GetWindowID(w))) app.asked_quit = true;
					if (e.type == SDL_EVENT_DROP_FILE) dropped.push_back(e.drop.data);
					if (e.type == SDL_EVENT_DROP_COMPLETE && !dropped.empty()) { app.picked(dropped); dropped.clear(); }
					if (e.type == SDL_EVENT_WINDOW_DISPLAY_SCALE_CHANGED && e.window.windowID == SDL_GetWindowID(w)) { scale = SDL_GetDisplayContentScale(SDL_GetDisplayForWindow(w)); if (scale <= 0) scale = 1; look(scale); height = 0; }
				}
				app.watch();
				uint64_t t = SDL_GetTicks();
				if (!redraw && t - drawn < 100) continue;
				if (redraw && t - drawn < 8) continue; // (the mouse can report a thousand times a second)
				drawn = t;
				if (redraw) redraw--;
				if (SDL_GetWindowFlags(w) & SDL_WINDOW_MINIMIZED) continue;
				ImGui_ImplSDLRenderer3_NewFrame();
				ImGui_ImplSDL3_NewFrame();
				ImGui::NewFrame();
				const ImGuiViewport *v = ImGui::GetMainViewport();
				ImGui::SetNextWindowPos(v->WorkPos);
				ImGui::SetNextWindowSize(v->WorkSize);
				ImGui::Begin("Vita", nullptr, ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoBringToFrontOnFocus);
				int need = (int)std::ceil(app.draw() + ImGui::GetStyle().WindowPadding.y);
				ImGui::End();
				ImGui::Render();
				const ImGuiIO &io = ImGui::GetIO();
				SDL_SetRenderScale(r, io.DisplayFramebufferScale.x, io.DisplayFramebufferScale.y);
				SDL_SetRenderDrawColor(r, 22, 33, 58, 255);
				SDL_RenderClear(r);
				ImGui_ImplSDLRenderer3_RenderDrawData(ImGui::GetDrawData(), r);
				SDL_RenderPresent(r);
				if (need != height) { height = need; SDL_SetWindowSize(w, (int)(440 * scale), need); redraw = 3; }
			}
			if (Place p = place_of(w); !(SDL_GetWindowFlags(w) & SDL_WINDOW_MINIMIZED) && (p.x != at.x || p.y != at.y)) place_write("panel", p);
			SDL_HideWindow(w);
		}
		app.quit();
	}
	ImGui_ImplSDLRenderer3_Shutdown();
	ImGui_ImplSDL3_Shutdown();
	ImGui::DestroyContext();
	SDL_DestroyRenderer(r);
	SDL_DestroyWindow(w);
	SDL_Quit();
	return code;
}
