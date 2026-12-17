# DualSense read straight from Windows HID (USB or Bluetooth), no extra software or drivers.
# stato() -> (set of Vita button names, {'left-stick': (x, y), 'right-stick': (x, y)}, touch) or None when none is connected;
# touch: the first finger on the touchpad in Vita front-touch units (1920 x 1088), or None.
import ctypes, threading, time
from ctypes import wintypes as W

VID, PIDS = 0x054C, (0x0CE6, 0x0DF2) # DualSense, DualSense Edge
_k32 = ctypes.windll.kernel32; _hid = ctypes.windll.hid; _sa = ctypes.windll.setupapi
_k32.CreateFileW.restype = W.HANDLE
_sa.SetupDiGetClassDevsW.restype = W.HANDLE
INVALID = W.HANDLE(-1).value

class GUID(ctypes.Structure):
    _fields_ = [('a', ctypes.c_uint32), ('b', ctypes.c_uint16), ('c', ctypes.c_uint16), ('d', ctypes.c_ubyte * 8)]
class IFDATA(ctypes.Structure):
    _fields_ = [('cbSize', W.DWORD), ('g', GUID), ('flags', W.DWORD), ('res', ctypes.c_void_p)]
class ATTR(ctypes.Structure):
    _fields_ = [('Size', W.ULONG), ('VendorID', ctypes.c_ushort), ('ProductID', ctypes.c_ushort), ('Version', ctypes.c_ushort)]

def _percorsi():
    g = GUID(); _hid.HidD_GetHidGuid(ctypes.byref(g))
    h = _sa.SetupDiGetClassDevsW(ctypes.byref(g), None, None, 0x12) # PRESENT | DEVICEINTERFACE
    if h == INVALID: return
    try:
        i = 0
        while True:
            d = IFDATA(); d.cbSize = ctypes.sizeof(IFDATA)
            if not _sa.SetupDiEnumDeviceInterfaces(W.HANDLE(h), None, ctypes.byref(g), i, ctypes.byref(d)): return
            i += 1
            n = W.DWORD(0)
            _sa.SetupDiGetDeviceInterfaceDetailW(W.HANDLE(h), ctypes.byref(d), None, 0, ctypes.byref(n), None)
            buf = ctypes.create_string_buffer(n.value)
            ctypes.c_uint32.from_buffer(buf).value = 8 if ctypes.sizeof(ctypes.c_void_p) == 8 else 6 # cbSize of the detail header
            if _sa.SetupDiGetDeviceInterfaceDetailW(W.HANDLE(h), ctypes.byref(d), buf, n, None, None):
                yield ctypes.wstring_at(ctypes.addressof(buf) + 4)
    finally: _sa.SetupDiDestroyDeviceInfoList(W.HANDLE(h))

def _apri():
    for p in _percorsi():
        f = _k32.CreateFileW(p, 0xC0000000, 3, None, 3, 0, None) # read/write, shared, OPEN_EXISTING
        if f in (INVALID, None):
            f = _k32.CreateFileW(p, 0x80000000, 3, None, 3, 0, None)
            if f in (INVALID, None): continue
        a = ATTR(); a.Size = ctypes.sizeof(ATTR)
        if _hid.HidD_GetAttributes(W.HANDLE(f), ctypes.byref(a)) and a.VendorID == VID and a.ProductID in PIDS:
            return f
        _k32.CloseHandle(W.HANDLE(f))
    return None

HAT = {0: {'up'}, 1: {'up', 'right'}, 2: {'right'}, 3: {'down', 'right'}, 4: {'down'}, 5: {'down', 'left'}, 6: {'left'}, 7: {'up', 'left'}}

def _decodifica(r):
    """Report -> (buttons, sticks). USB 0x01 (64 bytes) and Bluetooth 0x31 share the layout (Bluetooth one byte later);
    the short Bluetooth 0x01 report (before the full mode is asked for) has its own."""
    if r[0] == 0x01 and len(r) == 64: o = 1; b0, b1, b2 = r[8], r[9], r[10] # USB (the short Bluetooth 0x01 comes padded to 78)
    elif r[0] == 0x31 and len(r) >= 12: o = 2; b0, b1, b2 = r[9], r[10], r[11]
    elif r[0] == 0x01 and len(r) >= 10: o = 1; b0, b1, b2 = r[5], r[6], r[7]; r = r[:10] # (no touchpad in it)
    else: return None
    lx, ly, rx, ry = r[o], r[o + 1], r[o + 2], r[o + 3]
    toc = None # touchpad, first finger: 4 bytes at 32 after the sticks (bit 7 of the first = not touching), 1920 x 1080
    if len(r) >= o + 36 and not r[o + 32] & 0x80:
        x = r[o + 33] | (r[o + 34] & 15) << 8; y = r[o + 34] >> 4 | r[o + 35] << 4
        toc = (min(x, 1919), min(y * 1088 // 1080, 1087))
    t = set(HAT.get(b0 & 15, ()))
    for m, n in ((0x10, 'square'), (0x20, 'cross'), (0x40, 'circle'), (0x80, 'triangle')):
        if b0 & m: t.add(n)
    for m, n in ((1, 'l1'), (2, 'r1'), (4, 'l2'), (8, 'r2'), (0x10, 'select'), (0x20, 'start'), (0x40, 'l3'), (0x80, 'r3')): # L1/R1 = L and R of the console; Create = Select, Options = Start
        if b1 & m: t.add(n)
    if b2 & 1: t.add('ps')
    lv = {}
    for nome, x, y in (('left-stick', lx, ly), ('right-stick', rx, ry)):
        if abs(x - 128) > 24 or abs(y - 128) > 24: lv[nome] = (x & 0xF8, y & 0xF8)
    return t, lv, toc

class DualSense:
    def __init__(self):
        self.f = None; self.s = None; self.ultimo = 0; self.vivo = True
        threading.Thread(target=self._giro, daemon=True).start()
    def _giro(self):
        buf = ctypes.create_string_buffer(128); n = W.DWORD(0)
        while self.vivo:
            if self.f is None:
                self.f = _apri()
                if self.f is None: time.sleep(2); continue
            if not _k32.ReadFile(W.HANDLE(self.f), buf, 128, ctypes.byref(n), None) or not n.value:
                _k32.CloseHandle(W.HANDLE(self.f)); self.f = None; self.s = None; time.sleep(1); continue
            d = _decodifica(buf.raw[:n.value])
            if d: self.s = d; self.ultimo = time.time()
    def stato(self):
        return self.s if self.s and time.time() - self.ultimo < 1 else None
    def chiudi(self): self.vivo = False

if __name__ == '__main__': # prova: stampa i tasti premuti
    p = DualSense()
    while True:
        time.sleep(.2); print(p.stato())
