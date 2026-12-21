# finestra con lo schermo della Vita: mostra sempre l'ultima immagine arrivata, mai una coda.
import subprocess, threading, time, ctypes, os, sys, shutil
import numpy as np, cv2
# vcusb.py (from the vitacompanion fork, USB branch) sits next to this file; VCUSB_DIR can point elsewhere
sys.path.insert(0, os.environ.get('VCUSB_DIR', os.path.dirname(os.path.abspath(__file__))))
import vcusb
NOWIN = getattr(subprocess, 'CREATE_NO_WINDOW', 0)
TITOLO = 'PS Vita'
# vista.exe (folder vista/) draws each frame the moment it arrives, with RTX Video Super Resolution and HDR; without it, a plain OpenCV window
VISTA = os.path.join(os.path.dirname(os.path.abspath(__file__)), 'vista.exe')
U = ctypes.windll.user32
#        tasto Windows -> Vita
TASTI = {0x25: 'left', 0x26: 'up', 0x27: 'right', 0x28: 'down', 0x58: 'cross', 0x43: 'circle', 0x53: 'square', 0x44: 'triangle',
         0x51: 'l1', 0x45: 'r1', 0x31: 'l2', 0x33: 'r2', 0x0D: 'start', 0x08: 'select', 0x50: 'ps'}
PAD = {1: 'up', 2: 'down', 4: 'left', 8: 'right', 0x10: 'start', 0x20: 'select', 0x40: 'l3', 0x80: 'r3', 0x100: 'l1', 0x200: 'r1', # (l1 and r1 are L and R of the console)
       0x1000: 'cross', 0x2000: 'circle', 0x4000: 'square', 0x8000: 'triangle', 0x400: 'ps'}
class XPAD(ctypes.Structure):
    _fields_ = [('n', ctypes.c_uint32), ('b', ctypes.c_uint16), ('lt', ctypes.c_uint8), ('rt', ctypes.c_uint8),
                ('lx', ctypes.c_int16), ('ly', ctypes.c_int16), ('rx', ctypes.c_int16), ('ry', ctypes.c_int16)]
try: XI = ctypes.windll.xinput1_4; XGET = XI[100] # XInputGetStateEx: like XInputGetState, plus the Xbox button (0x400)
except (OSError, AttributeError): XI = XGET = None
_DS = None # DualSense read directly (dualsense.py), started with the first screen window

_RTX = None
def scheda_rtx():
    """Is there an NVIDIA RTX card (its driver has Super Resolution and RTX HDR)?"""
    global _RTX
    if _RTX is None:
        try: _RTX = 'RTX' in subprocess.run(['nvidia-smi', '--query-gpu=name', '--format=csv,noheader'], capture_output=True, text=True,
                                            timeout=5, creationflags=NOWIN).stdout
        except Exception: _RTX = False
    return _RTX

class Linea:
    """La porta comandi, aperta solo quando serve (dopo 3 s di silenzio si libera)."""
    def __init__(self): self.v = None; self.t = 0; self.l = threading.Lock()
    def cmd(self, c):
        with self.l:
            for giro in (0, 1):
                try:
                    if not self.v: self.v = vcusb.Vita()
                    self.t = time.monotonic(); return self.v.command(c)
                except Exception:
                    self._chiudi()
                    if giro: raise
    def tocca(self, remota): # a tiny file whose time changes: the emulators see the viewer is open (picture 1:1 for super resolution)
        with self.l:
            for giro in (0, 1):
                try:
                    if not self.v: self.v = vcusb.Vita()
                    self.t = time.monotonic()
                    if not getattr(self, 'cartella', False):
                        try: self.v.request(vcusb.MKDIR, remota.rsplit('/', 1)[0])
                        except vcusb.UsbError: pass
                        self.cartella = True
                    t = os.path.join(os.environ.get('TEMP', '.'), 'vita_vsr.txt'); open(t, 'w').write('%f\n' % time.time()); self.v.put(t, remota)
                    self._chiudi(); return # (the port free again at once: every 2 s it would never rest, and other tools found it busy)
                except Exception:
                    self._chiudi()
                    if giro: raise
    def _chiudi(self):
        if self.v:
            try: self.v.close()
            except Exception: pass
        self.v = None
    def riposo(self):
        if self.v and time.monotonic() - self.t > 3 and self.l.acquire(False):
            self._chiudi(); self.l.release()
    def chiudi(self):
        with self.l: self._chiudi()

class Schermo(threading.Thread):
    def __init__(self, video, audio, misura, dico=lambda s: None, nome=None, linea=None):
        super().__init__(daemon=True)
        self.video, self.audio, self.dico, self.nome, self.linea = video, audio, dico, nome, linea or Linea()
        self.W, self.H = map(int, misura.split('x')); self.N = self.W * self.H * 3 // 2
        self.vol = 0; self.s = None; self.img = None; self.n = 0; self.vivo = True; self.nuova = threading.Condition(); self.rec = None; self.file_rec = None; self.persi = 0; self.pronto = threading.Event()
    def _leggi(self):
        if os.path.exists(VISTA): self.f = self._visore(); self.pronto.set() # reads the camera itself and passes the frames on
        else: self._ffmpeg()
        self._riempi()
    def _ffmpeg(self):
        self.f = subprocess.Popen(['ffmpeg', '-hide_banner', '-loglevel', 'error', '-fflags', 'nobuffer', '-flags', 'low_delay', '-f', 'dshow', '-rtbufsize', '16M',
            '-video_size', '%dx%d' % (self.W, self.H), '-framerate', '60', '-i', 'video=' + self.video, '-fps_mode', 'passthrough', '-f', 'rawvideo', '-pix_fmt', 'nv12', '-'],
            stdout=subprocess.PIPE, stderr=subprocess.DEVNULL, stdin=subprocess.DEVNULL, creationflags=NOWIN)
    def _riempi(self):
        while self.vivo:
            b = bytearray(self.N); m = memoryview(b); k = 0
            while k < self.N:
                x = self.f.stdout.readinto(m[k:])
                if not x: self.vivo = False; break
                k += x
            if not self.vivo: break
            with self.nuova: self.img = b; self.n += 1; self.nuova.notify_all()
        with self.nuova: self.nuova.notify_all()
    def foto(self):
        if self.img is None: return
        n = self.nome('png'); cv2.imencode('.png', self._bgr())[1].tofile(n); self.dico('Photo: ' + os.path.basename(n))
    def _bgr(self): # full range, BT.601: what the Vita sends (cv2's own NV12 conversion wants 16-235 and crushes blacks)
        a = np.frombuffer(self.img, np.uint8).reshape(self.H * 3 // 2, self.W); c = cv2.resize(a[self.H:].reshape(self.H // 2, self.W // 2, 2), (self.W, self.H), interpolation=cv2.INTER_LINEAR)
        return cv2.cvtColor(cv2.merge([a[:self.H], c[:, :, 1], c[:, :, 0]]), cv2.COLOR_YCrCb2BGR)
    def registra(self):
        if self.rec:
            r, self.rec = self.rec, None
            try: r.stdin.close()
            except Exception: pass
            try: r.wait(8)
            except Exception: r.kill()
            self.dico('Recording saved: ' + os.path.basename(self.file_rec)); self.file_rec = None; return
        self.file_rec = self.nome('mp4')
        a = ['-f', 'dshow', '-thread_queue_size', '512', '-audio_buffer_size', '50', '-i', 'audio=' + self.audio] if self.audio else []
        self.rec = subprocess.Popen(['ffmpeg', '-y', '-loglevel', 'error', '-thread_queue_size', '64', '-use_wallclock_as_timestamps', '1', '-f', 'rawvideo', '-pix_fmt', 'nv12',
            '-video_size', '%dx%d' % (self.W, self.H), '-framerate', '60', '-i', '-'] + a + ['-fps_mode', 'cfr', '-r', '60', '-c:v', 'h264_nvenc', '-preset', 'p4', '-cq', '20',
            '-vf', 'scale=in_range=full:in_color_matrix=bt601:out_range=tv:out_color_matrix=bt709,format=yuv420p', '-colorspace', 'bt709', '-color_primaries', 'bt709', '-color_trc', 'bt709', '-color_range', 'tv', '-c:a', 'aac', '-b:a', '192k', '-shortest', self.file_rec], stdin=subprocess.PIPE, stderr=subprocess.DEVNULL, creationflags=NOWIN)
        threading.Thread(target=self._scrivi, args=(self.rec,), daemon=True).start(); self.dico('Recording')
    def _scrivi(self, r):
        u = -1
        while self.vivo and self.rec is r:
            with self.nuova:
                self.nuova.wait(1); n, b = self.n, self.img
            if n == u or b is None: continue
            u = n
            try: r.stdin.write(b)
            except Exception: break
    due = False # two players: Xbox pad = player 1, DualSense = player 2 (set by the app)
    def _comandi(self):
        global _DS
        giu = set(); leve = {}; toc = None
        if _DS is None:
            try: from dualsense import DualSense; _DS = DualSense()
            except Exception as e: self.dico('DualSense: %s' % e)
        while self.vivo:
            time.sleep(.008)
            h = U.FindWindowW(None, TITOLO); mio = h and U.GetForegroundWindow() == h
            ora = set(); lv = {}
            if mio:
                for k, t in TASTI.items():
                    if U.GetAsyncKeyState(k) & 0x8000: ora.add(t)
            p = XPAD(); xbox = False
            if XI and XGET(0, ctypes.byref(p)) == 0: # pads work with the window behind too (the keyboard only when it is in front)
                xbox = True
                for m, t in PAD.items():
                    if p.b & m: ora.add(t)
                ora |= {t for t, g in (('l2', p.lt), ('r2', p.rt)) if g > 60}
                for nome, x, y in (('left-stick', p.lx, p.ly), ('right-stick', p.rx, p.ry)):
                    if abs(x) > 6000 or abs(y) > 6000: lv[nome] = ((x + 32768) >> 8 & 0xF8, (32767 - y) >> 8 & 0xF8)
            d = _DS.stato() if _DS else None # DualSense (Windows driver, no Steam needed): added to the rest
            if d and self.due and xbox: # two players: the DualSense is the second (controller port 1), buttons only; its left stick = d-pad
                ora |= {'p2-' + {'l1': 'l', 'r1': 'r'}.get(t, t) for t in d[0] if t not in ('ps', 'l2', 'r2', 'l3', 'r3')} | ({'ps'} & d[0]) # PS button = Vita home, for either player
                x, y = d[1].get('left-stick', (128, 128))
                ora |= {'p2-' + t for t, su in (('left', x < 64), ('right', x > 192), ('up', y < 64), ('down', y > 192)) if su}
            elif d:
                ora |= d[0]
                for nome, v in d[1].items(): lv.setdefault(nome, v)
            c = ['press ' + t for t in ora - giu] + ['release ' + t for t in giu - ora]
            for nome in ('left-stick', 'right-stick'):
                if lv.get(nome) != leve.get(nome): c.append('press %s %d %d' % ((nome,) + lv[nome]) if nome in lv else 'release ' + nome)
            mt = self.mouse if mio else None
            if mt is None and d and d[2]: mt = d[2] # DualSense touchpad = front touch screen
            if mt != toc: c.append('press front-touch 0 %d %d' % mt if mt else 'release front-touch 0')
            if c:
                try: self.linea.cmd('; '.join(c))
                except Exception as e: self.dico('Controls: %s' % e); time.sleep(.5); continue # (not sent: the same change goes again next time)
            else: self.linea.riposo()
            giu, leve, toc = ora, lv, mt # what the Vita now holds
        fine = ['release ' + t for t in giu] + ['release ' + t for t in leve] + (['release front-touch 0'] if toc else [])
        for _ in range(3 if fine else 0): # let go of anything still held, or it stays held on the Vita
            try: self.linea.cmd('; '.join(fine)); break
            except Exception: time.sleep(.5)
        self.linea.chiudi()
    def _topo(self, e, x, y, fl, _):
        if e == cv2.EVENT_LBUTTONDOWN or (e == cv2.EVENT_MOUSEMOVE and self.mouse):
            self.mouse = (min(max(x * 1920 // self.W, 0), 1919), min(max(y * 1088 // self.H, 0), 1087))
        elif e == cv2.EVENT_LBUTTONUP: self.mouse = None
    def _ascolta(self):
        """(Ri)accende l'ascolto dell'audio della Vita al volume scelto; a volume 0 (muto) non lo apre neanche."""
        if self.s:
            try: self.s.terminate()
            except Exception: pass
            self.s = None
        if self.audio and self.vol > 0 and self.vivo:
            self.s = subprocess.Popen(['ffplay', '-hide_banner', '-loglevel', 'quiet', '-nodisp', '-volume', str(int(self.vol)), '-fflags', 'nobuffer', '-flags', 'low_delay',
                '-probesize', '32', '-analyzeduration', '0', '-f', 'dshow', '-audio_buffer_size', '20', '-i', 'audio=' + self.audio], creationflags=NOWIN)
    def volume(self, v):
        v = max(0, min(100, int(v)))
        if v != self.vol: self.vol = v; self._ascolta()
    sopra = False; vsync = rtx = True # always on top; V-Sync; RTX Super Resolution and HDR
    def _visore(self):
        return subprocess.Popen([VISTA, str(self.W), str(self.H), TITOLO, '--capture=' + self.video] + os.environ.get('VISTA_OPZ', '').split() + ['--top'] * self.sopra + ['--vsync'] * self.vsync + ['--monitor=' + os.environ.get('VITA_SCREEN', '0')] + ([] if self.rtx and scheda_rtx() else ['--norsr', '--nohdr']),
            stdin=subprocess.DEVNULL, stdout=subprocess.PIPE, stderr=open(os.path.join(os.path.dirname(os.path.abspath(__file__)), 'vista.log'), 'w'), creationflags=NOWIN, bufsize=0) # (what vista says: window, picture, super resolution on or off)
    def davanti(self, si): # always on top, on or off while the window is open
        self.sopra = bool(si); h = U.FindWindowW(None, TITOLO)
        if h: U.SetWindowPos(ctypes.c_void_p(h), ctypes.c_void_p(-1 if si else -2), 0, 0, 0, 0, 0x13)
        if h and os.path.exists(VISTA): U.PostMessageW(h, 0x8000, int(self.sopra), 0)
    def sincrono(self, si): # V-Sync, on or off while the window is open
        self.vsync = bool(si); h = U.FindWindowW(None, TITOLO)
        if h and os.path.exists(VISTA): U.PostMessageW(h, 0x8001, int(self.vsync), 0)
    def _topo_visore(self, h):
        """Touch in the viewer window: left button and cursor read from Windows (the picture is centred)."""
        if not (h and U.GetForegroundWindow() == h and U.GetAsyncKeyState(1) & 0x8000): self.mouse = None; return
        p = (ctypes.c_long * 2)(); r = (ctypes.c_long * 4)()
        U.GetCursorPos(p); U.ScreenToClient(h, p); U.GetClientRect(h, r)
        cw, ch = r[2], r[3]
        if cw < 1 or ch < 1: return
        s = min(cw / self.W, ch / self.H); x = (p[0] - (cw - self.W * s) / 2) / s; y = (p[1] - (ch - self.H * s) / 2) / s
        if self.mouse is None and not (0 <= x < self.W and 0 <= y < self.H): return # il clic e' sulle bande nere
        self.mouse = (min(max(int(x) * 1920 // self.W, 0), 1919), min(max(int(y) * 1088 // self.H, 0), 1087))
    def run(self):
        self.mouse = None
        threading.Thread(target=self._leggi, daemon=True).start()
        self._ascolta()
        if os.path.exists(VISTA):
            return self._run_visore()
        try:
            cv2.namedWindow(TITOLO, cv2.WINDOW_NORMAL | cv2.WINDOW_KEEPRATIO | cv2.WINDOW_GUI_NORMAL); cv2.resizeWindow(TITOLO, 1280, 725); cv2.setMouseCallback(TITOLO, self._topo)
            if self.sopra: cv2.setWindowProperty(TITOLO, cv2.WND_PROP_TOPMOST, 1)
            self.tc = threading.Thread(target=self._comandi, daemon=True); self.tc.start()
            u = 0; pieno = False; f2 = f3 = f1 = False; t0 = time.monotonic()
            while self.vivo:
                with self.nuova:
                    if self.n == u: self.nuova.wait(.03)
                    n = self.n
                if n != u:
                    self.persi += n - u - 1; u = n; cv2.imshow(TITOLO, self._bgr())
                k = cv2.waitKeyEx(1); mio = U.GetForegroundWindow() == U.FindWindowW(None, TITOLO)
                g = lambda c: bool(mio and U.GetAsyncKeyState(c) & 0x8000)
                if k == 27: break
                hw = U.FindWindowW(None, TITOLO)
                if hw and U.IsZoomed(hw) and not pieno: U.ShowWindow(hw, 9); pieno = True; cv2.setWindowProperty(TITOLO, cv2.WND_PROP_FULLSCREEN, 1) # maximize = full screen
                if g(0x7A) and not f1: pieno = not pieno; cv2.setWindowProperty(TITOLO, cv2.WND_PROP_FULLSCREEN, 1 if pieno else 0)
                f1 = g(0x7A)
                if g(0x71) and not f2: self.foto()
                f2 = g(0x71)
                if g(0x72) and not f3: self.registra()
                f3 = g(0x72)
                if u and time.monotonic() - t0 > 2 and cv2.getWindowProperty(TITOLO, cv2.WND_PROP_VISIBLE) < 1: break
                if not u and time.monotonic() - t0 > 12: self.dico('No picture from the Vita: press Restart and try again'); break
        finally:
            self.vivo = False
            if self.rec: self.registra()
            self.vivo = False; self._ascolta() # (con vivo = False chiude e basta)
            try: self.f.terminate()
            except Exception: pass
            try: cv2.destroyWindow(TITOLO)
            except Exception: pass
            for _ in range(3): cv2.waitKey(1)

    def _prova(self, f):
        try: f()
        except Exception: pass
    def _run_visore(self):
        p = None
        try:
            self.pronto.wait(5); p = self.f
            self.tc = threading.Thread(target=self._comandi, daemon=True); self.tc.start()
            u = 0; f2 = f3 = False; t0 = time.monotonic(); h = 0; tv = 0
            while self.vivo and p.poll() is None:
                if self.linea and time.monotonic() - tv > 2: # (in the background: the port can be busy for a moment)
                    tv = time.monotonic(); threading.Thread(target=lambda: self._prova(lambda: self.linea.tocca('ux0:data/vita_pc/vsr')), daemon=True).start()
                with self.nuova:
                    if self.n == u: self.nuova.wait(.008)
                    u = self.n
                if not h: h = U.FindWindowW(None, TITOLO)
                self._topo_visore(h)
                mio = h and U.GetForegroundWindow() == h
                g = lambda c: bool(mio and U.GetAsyncKeyState(c) & 0x8000)
                if g(0x71) and not f2: self.foto()
                f2 = g(0x71)
                if g(0x72) and not f3: self.registra()
                f3 = g(0x72)
                if not u and time.monotonic() - t0 > 12: self.dico('No picture from the Vita: press Restart and try again'); break
        finally:
            self.vivo = False
            if self.rec: self.registra()
            self._ascolta()
            if p:
                h = U.FindWindowW(None, TITOLO)
                if h: U.PostMessageW(h, 0x10, 0, 0) # (closes by itself, so it can stop the camera)
                try: p.wait(3)
                except Exception: p.kill()

class Pad:
    """The PC pads (and their PS/Xbox button) without the screen window: the Vita is played on its own screen."""
    due = False; mouse = None
    def __init__(self, linea, dico=lambda s: None):
        self.linea, self.dico, self.vivo = linea, dico, True
        self.t = threading.Thread(target=self._comandi, daemon=True); self.t.start()
    _comandi = Schermo._comandi
    def acceso(self): return self.t.is_alive()
