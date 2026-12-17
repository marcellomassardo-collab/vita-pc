// The Vita as a USB camera. Opened and destroyed on the same thread.
#pragma once
#include "frames.h"
#include <memory>

struct Camera {
	virtual ~Camera() {}
	static bool present();
	static std::unique_ptr<Camera> open(Frames &f); // null when it does not open
};
