# finestra con lo schermo della Vita: mostra sempre l'ultima immagine arrivata, mai una coda.
import subprocess, threading, time, ctypes, os, sys, shutil
import numpy as np, cv2
# vcusb.py (from the vitacompanion fork, USB branch) sits next to this file; VCUSB_DIR can point elsewhere
sys.path.insert(0, os.environ.get('VCUSB_DIR', os.path.dirname(os.path.abspath(__file__))))
import vcusb
NOWIN = getattr(subprocess, 'CREATE_NO_WINDOW', 0)
TITOLO = 'PS Vita'
# finestra disegnata da mpv sulla scheda NVIDIA: RTX Video Super Resolution + RTX Video HDR (driver), se c'e' mpv
# mpv (optional, for the RTX upscaling view): MPV = path of mpv.exe, its portable_config folder beside it
MPV = os.environ.get('MPV', shutil.which('mpv') or 'mpv.exe'); MPV_CONF = os.path.join(os.path.dirname(MPV), 'portable_config')
U = ctypes.windll.user32
#        tasto Windows -> Vita
TASTI = {0x25: 'left', 0x26: 'up', 0x27: 'right', 0x28: 'down', 0x58: 'cross', 0x43: 'circle', 0x53: 'square', 0x44: 'triangle',
         0x51: 'l', 0x45: 'r', 0x0D: 'start', 0x08: 'select', 0x50: 'ps'}
PAD = {1: 'up', 2: 'down', 4: 'left', 8: 'right', 0x10: 'start', 0x20: 'select', 0x100: 'l', 0x200: 'r',
       0x1000: 'cross', 0x2000: 'circle', 0x4000: 'square', 0x8000: 'triangle', 0x400: 'ps'}
class XPAD(ctypes.Structure):
    _fields_ = [('n', ctypes.c_uint32), ('b', ctypes.c_uint16), ('lt', ctypes.c_uint8), ('rt', ctypes.c_uint8),
                ('lx', ctypes.c_int16), ('ly', ctypes.c_int16), ('rx', ctypes.c_int16), ('ry', ctypes.c_int16)]
try: XI = ctypes.windll.xinput1_4; XGET = XI[100] # XInputGetStateEx: like XInputGetState, plus the Xbox button (0x400)
except (OSError, AttributeError): XI = XGET = None
_DS = None # DualSense read directly (dualsense.py), started with the first screen window

_RTX = None
def scheda_rtx():
    """C'e' una scheda NVIDIA RTX (VSR e RTX HDR del driver)? Senza, resta la finestra normale."""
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
        self.vol = 0; self.s = None; self.img = None; self.n = 0; self.vivo = True; self.nuova = threading.Condition(); self.rec = None; self.file_rec = None; self.persi = 0
    def _leggi(self):
        self.f = subprocess.Popen(['ffmpeg', '-hide_banner', '-loglevel', 'error', '-fflags', 'nobuffer', '-flags', 'low_delay', '-f', 'dshow', '-rtbufsize', '16M',
            '-video_size', '%dx%d' % (self.W, self.H), '-framerate', '60', '-i', 'video=' + self.video, '-fps_mode', 'passthrough', '-f', 'rawvideo', '-pix_fmt', 'nv12', '-'],
            stdout=subprocess.PIPE, stderr=subprocess.DEVNULL, stdin=subprocess.DEVNULL, creationflags=NOWIN)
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
        n = self.nome('png'); cv2.imencode('.png', self._bgr())[1].tofile(n); self.dico('Foto: ' + os.path.basename(n))
    def _bgr(self): return cv2.cvtColor(np.frombuffer(self.img, np.uint8).reshape(self.H * 3 // 2, self.W), cv2.COLOR_YUV2BGR_NV12)
    def registra(self):
        if self.rec:
            r, self.rec = self.rec, None
            try: r.stdin.close()
            except Exception: pass
            try: r.wait(8)
            except Exception: r.kill()
            self.dico('Registrazione salvata: ' + os.path.basename(self.file_rec)); self.file_rec = None; return
        self.file_rec = self.nome('mp4')
        a = ['-f', 'dshow', '-thread_queue_size', '512', '-audio_buffer_size', '50', '-i', 'audio=' + self.audio] if self.audio else []
        self.rec = subprocess.Popen(['ffmpeg', '-y', '-loglevel', 'error', '-thread_queue_size', '64', '-use_wallclock_as_timestamps', '1', '-f', 'rawvideo', '-pix_fmt', 'nv12',
            '-video_size', '%dx%d' % (self.W, self.H), '-framerate', '60', '-i', '-'] + a + ['-fps_mode', 'cfr', '-r', '60', '-c:v', 'h264_nvenc', '-preset', 'p4', '-cq', '20',
            '-pix_fmt', 'yuv420p', '-c:a', 'aac', '-b:a', '192k', '-shortest', self.file_rec], stdin=subprocess.PIPE, stderr=subprocess.DEVNULL, creationflags=NOWIN)
        threading.Thread(target=self._scrivi, args=(self.rec,), daemon=True).start(); self.dico('Sto registrando')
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
                for nome, x, y in (('left-stick', p.lx, p.ly), ('right-stick', p.rx, p.ry)):
                    if abs(x) > 6000 or abs(y) > 6000: lv[nome] = ((x + 32768) >> 8 & 0xF8, (32767 - y) >> 8 & 0xF8)
            d = _DS.stato() if _DS else None # DualSense (Windows driver, no Steam needed): added to the rest
            if d and self.due and xbox: # two players: the DualSense is the second (controller port 1), buttons only; its left stick = d-pad
                ora |= {'p2-' + t for t in d[0] if t != 'ps'} | ({'ps'} & d[0]) # PS button = Vita home, for either player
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
                except Exception as e: self.dico('Comandi: %s' % e); time.sleep(.5); continue # (not sent: the same change goes again next time)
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
    def _schermo_grande(self):
        """Numero per mpv (stesso ordine di Windows) dello schermo piu' alto: il proiettore 4K HDR."""
        hs = self._alti()
        return hs.index(max(hs)) if hs else 0
    def _alto_schermi(self): return max(self._alti() or [1080])
    def _alti(self):
        hs = []
        P = ctypes.WINFUNCTYPE(ctypes.c_int, ctypes.c_void_p, ctypes.c_void_p, ctypes.POINTER(ctypes.c_long * 4), ctypes.c_void_p)
        try: vecchio = U.SetThreadDpiAwarenessContext(ctypes.c_void_p(-4)) # pixel veri (non quelli ridotti dal ridimensionamento di Windows)
        except Exception: vecchio = None
        U.EnumDisplayMonitors(None, None, P(lambda h, d, r, p: hs.append(r.contents[3] - r.contents[1]) or 1), None)
        if vecchio: U.SetThreadDpiAwarenessContext(ctypes.c_void_p(vecchio))
        return hs
    def _mpv(self):
        return subprocess.Popen([MPV, '--config-dir=' + MPV_CONF, '--no-config', '--input-conf=' + os.path.join(MPV_CONF, 'input.conf'),
            '--no-input-default-bindings', '--title=' + TITOLO, '--force-window=yes', '--screen=%d' % self._schermo_grande(), '--fs-screen=%d' % self._schermo_grande(), '--geometry=1280x725', '--hidpi-window-scale=no', # (misura in pixel veri, come la finestra di prima)
             '--osc=no', '--osd-level=0', '--audio=no',
            '--cursor-autohide=no', '--profile=low-latency', '--untimed', '--vo=gpu-next', '--gpu-api=d3d11', '--d3d11-adapter=NVIDIA',
            '--target-colorspace-hint=yes', '--scale=ewa_lanczossharp', '--dscale=mitchell',
            # VSR porta l'immagine all'altezza dello schermo piu' alto, poi RTX HDR (tutti e due dal driver NVIDIA)
            '--vf=d3d11vpp=scale=%g:scaling-mode=nvidia:nvidia-true-hdr' % max(1.0, round(self._alto_schermi() / self.H, 2)),
           
            '--demuxer=rawvideo', '--demuxer-rawvideo-w=%d' % self.W, '--demuxer-rawvideo-h=%d' % self.H, '--demuxer-rawvideo-mp-format=nv12',
            '--demuxer-rawvideo-fps=60', '-'], stdin=subprocess.PIPE, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL, creationflags=NOWIN)
    def _topo_mpv(self, h):
        """Il touch con la finestra di mpv: il tasto sinistro e il cursore letti da Windows (immagine centrata nella finestra)."""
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
        if getattr(self, 'rtx', False) and os.path.exists(MPV) and scheda_rtx():
            return self._run_mpv()
        try:
            cv2.namedWindow(TITOLO, cv2.WINDOW_NORMAL | cv2.WINDOW_KEEPRATIO | cv2.WINDOW_GUI_NORMAL); cv2.resizeWindow(TITOLO, 1280, 725); cv2.setMouseCallback(TITOLO, self._topo)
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
                if not u and time.monotonic() - t0 > 12: self.dico('Nessuna immagine dalla Vita: premi Riavvia e riprova'); break
        finally:
            self.vivo = False
            if self.rec: self.registra()
            self.vivo = False; self._ascolta() # (con vivo = False chiude e basta)
            try: self.f.terminate()
            except Exception: pass
            try: cv2.destroyWindow(TITOLO)
            except Exception: pass
            for _ in range(3): cv2.waitKey(1)

    def _run_mpv(self):
        p = None
        try:
            p = self._mpv()
            self.tc = threading.Thread(target=self._comandi, daemon=True); self.tc.start()
            u = 0; f2 = f3 = False; t0 = time.monotonic(); h = 0
            while self.vivo and p.poll() is None:
                with self.nuova:
                    if self.n == u: self.nuova.wait(.008)
                    n, b = self.n, self.img
                if n != u and b is not None:
                    self.persi += n - u - 1; u = n
                    try: p.stdin.write(b); p.stdin.flush()
                    except Exception: break
                if not h: h = U.FindWindowW(None, TITOLO)
                self._topo_mpv(h)
                if h and U.IsZoomed(h): # the maximize button = full screen without the title bar (F11 brings the window back)
                    U.ShowWindow(h, 9); U.PostMessageW(h, 0x100, 0x7A, 0x00570001); U.PostMessageW(h, 0x101, 0x7A, 0xC0570001)
                mio = h and U.GetForegroundWindow() == h
                g = lambda c: bool(mio and U.GetAsyncKeyState(c) & 0x8000)
                if g(0x71) and not f2: self.foto()
                f2 = g(0x71)
                if g(0x72) and not f3: self.registra()
                f3 = g(0x72)
                if not u and time.monotonic() - t0 > 12: self.dico('Nessuna immagine dalla Vita: premi Riavvia e riprova'); break
        finally:
            self.vivo = False
            if self.rec: self.registra()
            self._ascolta()
            try: self.f.terminate()
            except Exception: pass
            if p:
                try: p.stdin.close()
                except Exception: pass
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
