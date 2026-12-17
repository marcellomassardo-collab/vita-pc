#include "viewer.h"
#include <algorithm>

int Viewer::touch_at(double x, double y, double cw, double ch, int W, int H, bool already)
{
	if (cw < 1 || ch < 1) return NO_TOUCH;
	double s = std::min(cw / W, ch / H);
	x = (x - (cw - W * s) / 2) / (W * s);
	y = (y - (ch - H * s) / 2) / (H * s);
	if (!already && (x < 0 || x >= 1 || y < 0 || y >= 1)) return NO_TOUCH; // the click is on the black bands
	return std::clamp((int)(x * 1920), 0, 1919) << 16 | std::clamp((int)(y * 1088), 0, 1087);
}
