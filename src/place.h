// Where the user left a window: kept in a small file for each, in the user's own settings folder.
#pragma once
#include <SDL3/SDL.h>
#include <cstdio>
#include <string>

struct Place { int x = 0, y = 0, w = 0, h = 0; bool operator==(const Place &o) const { return x == o.x && y == o.y && w == o.w && h == o.h; } };
inline std::string place_file(const char *name)
{
	char *p = SDL_GetPrefPath(nullptr, "Vita Screen");
	std::string s = p ? std::string(p) + name + ".txt" : "";
	SDL_free(p);
	return s;
}
inline bool place_read(const char *name, Place &p)
{
	size_t n = 0;
	char *s = (char *)SDL_LoadFile(place_file(name).c_str(), &n); // (it ends with a zero)
	Place q;
	const bool ok = s && SDL_sscanf(s, "%d %d %d %d", &q.x, &q.y, &q.w, &q.h) == 4 && q.w >= 100 && q.h >= 60 && q.w < 20000 && q.h < 20000;
	SDL_free(s);
	if (ok) p = q;
	return ok;
}
inline void place_write(const char *name, const Place &p)
{
	const std::string s = std::to_string(p.x) + " " + std::to_string(p.y) + " " + std::to_string(p.w) + " " + std::to_string(p.h) + "\n";
	SDL_SaveFile(place_file(name).c_str(), s.data(), s.size());
}
// SDL's windows: on a screen that is there, with the title bar within reach
inline Place place_of(SDL_Window *w) { Place p; SDL_GetWindowPosition(w, &p.x, &p.y); SDL_GetWindowSize(w, &p.w, &p.h); return p; }
inline bool place_seen(const Place &p)
{
	const SDL_Point c = {p.x + p.w / 2, p.y + 10};
	int n = 0;
	bool in = false;
	SDL_DisplayID *d = SDL_GetDisplays(&n);
	for (int i = 0; i < n; i++) { SDL_Rect r; if (SDL_GetDisplayUsableBounds(d[i], &r) && SDL_PointInRect(&c, &r)) in = true; }
	SDL_free(d);
	return in;
}
