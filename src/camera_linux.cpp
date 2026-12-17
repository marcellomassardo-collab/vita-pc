// The Vita's camera through Video4Linux, with the fewest buffers it works with.
#include "camera.h"
#include <SDL3/SDL_log.h>
#include <atomic>
#include <cerrno>
#include <cstring>
#include <fcntl.h>
#include <filesystem>
#include <linux/videodev2.h>
#include <poll.h>
#include <string>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <thread>
#include <unistd.h>

static int ask(int f, unsigned long r, void *p) { int n; do n = ioctl(f, r, p); while (n < 0 && errno == EINTR); return n; }

static int open_vita()
{
	std::error_code e;
	for (auto &x : std::filesystem::directory_iterator("/dev", e)) {
		std::string n = x.path().string();
		if (n.compare(0, 10, "/dev/video")) continue;
		int f = open(n.c_str(), O_RDWR | O_NONBLOCK);
		if (f < 0) continue;
		v4l2_capability c = {};
		if (!ask(f, VIDIOC_QUERYCAP, &c) && strstr((const char *)c.card, "vitastream") && (c.device_caps & V4L2_CAP_VIDEO_CAPTURE)) return f;
		close(f);
	}
	return -1;
}

struct LinuxCamera : Camera {
	Frames &f;
	int d = -1;
	struct Buf { void *p; size_t n; };
	std::vector<Buf> bufs;
	std::atomic<bool> on{true};
	std::thread t;
	explicit LinuxCamera(Frames &x) : f(x) {}
	~LinuxCamera()
	{
		on = false;
		if (t.joinable()) t.join();
		if (d >= 0) { int k = V4L2_BUF_TYPE_VIDEO_CAPTURE; ask(d, VIDIOC_STREAMOFF, &k); }
		for (auto &b : bufs) munmap(b.p, b.n);
		if (d >= 0) close(d);
	}
	bool size(int w)
	{
		v4l2_format q = {};
		q.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
		q.fmt.pix.width = w; q.fmt.pix.height = f.H; q.fmt.pix.pixelformat = V4L2_PIX_FMT_NV12; q.fmt.pix.field = V4L2_FIELD_NONE;
		return !ask(d, VIDIOC_S_FMT, &q) && (int)q.fmt.pix.width == w && (int)q.fmt.pix.height == f.H && q.fmt.pix.pixelformat == V4L2_PIX_FMT_NV12;
	}
	bool start()
	{
		if ((d = open_vita()) < 0) return false;
		f.light = f.W == 960 && f.H == 544 && size(800);
		if (!f.light && !size(f.W)) { SDL_Log("camera: no such size"); return false; }
		SDL_Log("camera: %s", f.light ? "light 960x544" : "plain NV12");
		v4l2_streamparm s = {};
		s.type = V4L2_BUF_TYPE_VIDEO_CAPTURE;
		s.parm.capture.timeperframe = {1, 60};
		ask(d, VIDIOC_S_PARM, &s);
		v4l2_requestbuffers r = {};
		r.count = 3; r.type = V4L2_BUF_TYPE_VIDEO_CAPTURE; r.memory = V4L2_MEMORY_MMAP;
		if (ask(d, VIDIOC_REQBUFS, &r) || r.count < 2) return false;
		for (unsigned i = 0; i < r.count; i++) {
			v4l2_buffer b = {};
			b.type = r.type; b.memory = r.memory; b.index = i;
			if (ask(d, VIDIOC_QUERYBUF, &b)) return false;
			void *p = mmap(nullptr, b.length, PROT_READ | PROT_WRITE, MAP_SHARED, d, b.m.offset);
			if (p == MAP_FAILED) return false;
			bufs.push_back({p, b.length});
			if (ask(d, VIDIOC_QBUF, &b)) return false;
		}
		int k = V4L2_BUF_TYPE_VIDEO_CAPTURE;
		if (ask(d, VIDIOC_STREAMON, &k)) { SDL_Log("camera: %s", strerror(errno)); return false; }
		t = std::thread([this] { run(); });
		return true;
	}
	void run()
	{
		while (on) {
			pollfd q = {d, POLLIN, 0};
			if (poll(&q, 1, 200) <= 0) continue;
			v4l2_buffer b = {};
			b.type = V4L2_BUF_TYPE_VIDEO_CAPTURE; b.memory = V4L2_MEMORY_MMAP;
			if (ask(d, VIDIOC_DQBUF, &b)) { if (errno == EAGAIN) continue; SDL_Log("camera: %s", strerror(errno)); return; }
			if (!(b.flags & V4L2_BUF_FLAG_ERROR)) f.push((const uint8_t *)bufs[b.index].p, b.bytesused);
			ask(d, VIDIOC_QBUF, &b);
		}
	}
};

bool Camera::present() { int f = open_vita(); if (f >= 0) close(f); return f >= 0; }

std::unique_ptr<Camera> Camera::open(Frames &f)
{
	auto c = std::make_unique<LinuxCamera>(f);
	if (!c->start()) return nullptr;
	return c;
}
