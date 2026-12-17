// Records the Vita's pictures and sound to an MP4, with ffmpeg.
#pragma once
#include "frames.h"
#include "sound.h"
#include <string>
#include <thread>

class Recorder {
public:
	~Recorder() { stop(); if (t.joinable()) t.join(); }
	void start(Frames &f, Sound &s, const std::string &file, std::function<void(std::string)> say);
	void stop() { on = false; }
	bool recording() const { return on; } // still asked to
	bool busy() const { return working; } // still writing: the pictures must stay
private:
	bool run(Frames &f, Sound &s, const std::string &file);
	std::atomic<bool> on{false}, working{false};
	std::thread t;
};
