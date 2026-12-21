// The virtual monitor of the Virtual Display Driver (Root\MttVDD), joined to the desktop while the Vita shows it and
// let go afterwards (what "Disconnect this display" does in Windows' settings: no administrator needed), so the mouse
// and the windows do not get lost on a screen nobody sees.
#pragma once
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <string>
#include <vector>

namespace vdd {

// the display paths of the virtual monitor: its target's device path names the driver
inline bool is_vdd(const DISPLAYCONFIG_PATH_INFO &p)
{
	DISPLAYCONFIG_TARGET_DEVICE_NAME t = {};
	t.header.type = DISPLAYCONFIG_DEVICE_INFO_GET_TARGET_NAME;
	t.header.size = sizeof t;
	t.header.adapterId = p.targetInfo.adapterId;
	t.header.id = p.targetInfo.id;
	if (DisplayConfigGetDeviceInfo(&t.header) != ERROR_SUCCESS) return false;
	// (its monitor: "VDD by MTT", hardware id MTT1337)
	std::wstring path = t.monitorDevicePath, name = t.monitorFriendlyDeviceName;
	for (auto &c : path) c = (wchar_t)towupper(c);
	return path.find(L"#MTT1337#") != std::wstring::npos || name.find(L"VDD by MTT") != std::wstring::npos;
}

inline bool query(UINT32 flags, std::vector<DISPLAYCONFIG_PATH_INFO> &paths, std::vector<DISPLAYCONFIG_MODE_INFO> &modes)
{
	for (int tries = 0; tries < 4; tries++) {
		UINT32 np = 0, nm = 0;
		if (GetDisplayConfigBufferSizes(flags, &np, &nm) != ERROR_SUCCESS) return false;
		paths.resize(np); modes.resize(nm);
		LONG r = QueryDisplayConfig(flags, &np, paths.data(), &nm, modes.data(), nullptr);
		if (r == ERROR_INSUFFICIENT_BUFFER) continue;
		if (r != ERROR_SUCCESS) return false;
		paths.resize(np); modes.resize(nm);
		return true;
	}
	return false;
}

// 1 joined, 0 there but not joined, -1 no virtual monitor
inline int state()
{
	std::vector<DISPLAYCONFIG_PATH_INFO> paths; std::vector<DISPLAYCONFIG_MODE_INFO> modes;
	if (!query(QDC_ALL_PATHS, paths, modes)) return -1;
	int s = -1;
	for (auto &p : paths)
		if (p.targetInfo.targetAvailable && is_vdd(p)) {
			if (p.flags & DISPLAYCONFIG_PATH_ACTIVE) return 1;
			s = 0;
		}
	return s;
}

// where the virtual monitor sits in the desktop: kept in HKCU\Software\VitaSecondScreen (where the user last put it;
// at first on the left of the main screen, top edges in line)
inline bool saved_place(POINTL &at)
{
	DWORD v[2], n = sizeof v;
	if (RegGetValueW(HKEY_CURRENT_USER, L"Software\\VitaSecondScreen", L"Place", RRF_RT_REG_BINARY, nullptr, v, &n) != ERROR_SUCCESS || n != sizeof v) return false;
	at.x = (LONG)v[0]; at.y = (LONG)v[1];
	return true;
}
inline void save_place(POINTL at)
{
	HKEY k;
	if (RegCreateKeyExW(HKEY_CURRENT_USER, L"Software\\VitaSecondScreen", 0, nullptr, 0, KEY_WRITE, nullptr, &k, nullptr) != ERROR_SUCCESS) return;
	const DWORD v[2] = {(DWORD)at.x, (DWORD)at.y};
	RegSetValueExW(k, L"Place", 0, REG_BINARY, (const BYTE *)v, sizeof v);
	RegCloseKey(k);
}
inline DISPLAYCONFIG_SOURCE_MODE *vdd_source(std::vector<DISPLAYCONFIG_PATH_INFO> &paths, std::vector<DISPLAYCONFIG_MODE_INFO> &modes)
{
	for (auto &p : paths)
		if (is_vdd(p) && p.sourceInfo.modeInfoIdx < modes.size() && modes[p.sourceInfo.modeInfoIdx].infoType == DISPLAYCONFIG_MODE_INFO_TYPE_SOURCE)
			return &modes[p.sourceInfo.modeInfoIdx].sourceMode;
	return nullptr;
}
// the virtual monitor where it was last time (or on the left of the main screen)
inline void place()
{
	std::vector<DISPLAYCONFIG_PATH_INFO> paths; std::vector<DISPLAYCONFIG_MODE_INFO> modes;
	if (!query(QDC_ONLY_ACTIVE_PATHS, paths, modes)) return;
	DISPLAYCONFIG_SOURCE_MODE *m = vdd_source(paths, modes);
	if (!m) return;
	POINTL at;
	if (!saved_place(at)) { at.x = -(LONG)m->width; at.y = 0; }
	if (m->position.x == at.x && m->position.y == at.y) return;
	m->position = at;
	SetDisplayConfig((UINT32)paths.size(), paths.data(), (UINT32)modes.size(), modes.data(),
	                 SDC_APPLY | SDC_USE_SUPPLIED_DISPLAY_CONFIG | SDC_ALLOW_CHANGES | SDC_SAVE_TO_DATABASE);
}

// the virtual monitor out of the desktop (its place remembered)
inline bool leave()
{
	std::vector<DISPLAYCONFIG_PATH_INFO> paths; std::vector<DISPLAYCONFIG_MODE_INFO> modes;
	if (!query(QDC_ONLY_ACTIVE_PATHS, paths, modes)) return false;
	if (auto *m = vdd_source(paths, modes)) save_place(m->position);
	std::vector<DISPLAYCONFIG_PATH_INFO> keep;
	bool found = false;
	for (auto &p : paths) {
		if (is_vdd(p)) found = true;
		else keep.push_back(p);
	}
	if (!found) return true;
	if (keep.empty()) return false; // (never the last screen)
	return SetDisplayConfig((UINT32)keep.size(), keep.data(), (UINT32)modes.size(), modes.data(),
	                        SDC_APPLY | SDC_USE_SUPPLIED_DISPLAY_CONFIG | SDC_ALLOW_CHANGES | SDC_SAVE_TO_DATABASE) == ERROR_SUCCESS;
}

// the virtual monitor in the desktop, extending it (Windows places it, at the side of the others)
inline bool join()
{
	std::vector<DISPLAYCONFIG_PATH_INFO> paths; std::vector<DISPLAYCONFIG_MODE_INFO> modes;
	if (!query(QDC_ALL_PATHS, paths, modes)) return false;
	std::vector<DISPLAYCONFIG_PATH_INFO> want;
	bool added = false;
	for (auto &p : paths) {
		if (p.flags & DISPLAYCONFIG_PATH_ACTIVE) { want.push_back(p); continue; }
		if (added || !p.targetInfo.targetAvailable || !is_vdd(p)) continue;
		// a source not used by an active path (one source a screen when extending)
		bool used = false;
		for (auto &q : paths)
			if ((q.flags & DISPLAYCONFIG_PATH_ACTIVE) && q.sourceInfo.adapterId.LowPart == p.sourceInfo.adapterId.LowPart &&
			    q.sourceInfo.adapterId.HighPart == p.sourceInfo.adapterId.HighPart && q.sourceInfo.id == p.sourceInfo.id)
				used = true;
		if (used) continue;
		DISPLAYCONFIG_PATH_INFO n = p;
		n.flags |= DISPLAYCONFIG_PATH_ACTIVE;
		n.sourceInfo.modeInfoIdx = DISPLAYCONFIG_PATH_MODE_IDX_INVALID;
		n.targetInfo.modeInfoIdx = DISPLAYCONFIG_PATH_MODE_IDX_INVALID;
		want.push_back(n);
		added = true;
	}
	if (!added) return state() == 1;
	// the screens already there keep their modes and places; the new one gets its own from Windows
	for (auto &p : want)
		if (!(p.flags & DISPLAYCONFIG_PATH_ACTIVE)) p.flags |= DISPLAYCONFIG_PATH_ACTIVE;
	if (SetDisplayConfig((UINT32)want.size(), want.data(), (UINT32)modes.size(), modes.data(),
	                     SDC_APPLY | SDC_USE_SUPPLIED_DISPLAY_CONFIG | SDC_ALLOW_CHANGES | SDC_SAVE_TO_DATABASE) != ERROR_SUCCESS) return false;
	place();
	return true;
}

} // namespace vdd
