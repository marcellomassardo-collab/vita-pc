# Vita sul PC via cavo USB: schermo, audio, foto, video, file, comandi.
import os, sys, time, threading, subprocess, queue, datetime, traceback, shutil
# vcusb.py (from the vitacompanion fork, USB branch) sits next to this file; VCUSB_DIR can point elsewhere
sys.path.insert(0, os.environ.get('VCUSB_DIR', os.path.dirname(os.path.abspath(__file__))))
sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import vcusb
import tkinter as tk
from tkinter import filedialog, simpledialog, messagebox
_D = os.path.dirname(os.path.abspath(__file__)); OUT = os.path.join(_D, 'catture' if os.path.isdir(os.path.join(_D, 'catture')) else 'captures')
NOWIN = getattr(subprocess, 'CREATE_NO_WINDOW', 0)
AUDIO, VIDEO = 'Linea (vitastream)', 'vitastream'
MISURE = {'Smooth (864x488)': '864x488', 'Sharp (960x544)': '960x544', 'Light (480x272)': '480x272'}

def dispositivi():
    r = subprocess.run(['ffmpeg', '-hide_banner', '-list_devices', 'true', '-f', 'dshow', '-i', 'dummy'],
        capture_output=True, text=True, errors='replace', creationflags=NOWIN).stderr
    v = a = None
    for l in r.splitlines():
        if 'vitastream' in l and '"' in l:
            n = l.split('"')[1]
            if '(video)' in l: v = n
            elif '(audio)' in l: a = n
    return v, a

def prepara(stato=lambda s: None):
    """Accende video e audio se non lo sono gia'. Restituisce i nomi dei dispositivi."""
    v, a = dispositivi()
    if v: return v, a
    if not vcusb.WindowsPort.find(): raise RuntimeError('The Vita is not there: plug in the cable and turn it on (wait 20 seconds after it starts).')
    stato('Starting the Vita video...')
    with vcusb.Vita() as x: x.command('usb video')
    for i in range(25):
        time.sleep(1); v, a = dispositivi()
        if v and a: time.sleep(1); return v, a
    raise RuntimeError('The video does not start. Restart the Vita and try again.')

def nome(est):
    os.makedirs(OUT, exist_ok=True)
    return os.path.join(OUT, datetime.datetime.now().strftime('vita_%Y%m%d_%H%M%S.') + est)

class App(tk.Tk):
    def __init__(self):
        super().__init__(); self.title('Vita'); self.resizable(False, False); self.configure(bg='#16213a', padx=14, pady=12)
        from schermo import Linea; self.sch = self.pad = None; self.linea = Linea(); self.q = queue.Queue(); self.occupato = False
        self.misura = tk.StringVar(value=list(MISURE)[1]) # Sharp: the Vita's real resolution
        def b(t, f, r, c, **k):
            x = tk.Button(self, text=t, command=f, width=20, height=2, font=('Segoe UI', 11), bg='#24416e', fg='white', activebackground='#35609f', relief='flat', **k)
            x.grid(row=r, column=c, padx=5, pady=5); return x
        self.b_sch = b('▶  Show the Vita', self.guarda, 0, 0); self.b_reg = b('●  Record', self.registra, 0, 1)
        b('Photo', self.foto, 1, 0); b('Open the folder', lambda: (os.makedirs(OUT, exist_ok=True), os.startfile(OUT)), 1, 1)
        b('Send files to the Vita', self.manda, 2, 0); b('Get files from the Vita', self.prendi, 2, 1)
        b('Vita screen off', lambda: self.pannello(False), 3, 0); b('Vita screen on', lambda: self.pannello(True), 3, 1)
        b('Unlock the Vita', self.sblocca, 4, 0); b('Restart the Vita', self.riavvia, 4, 1)
        m = tk.OptionMenu(self, self.misura, *MISURE); m.configure(bg='#16213a', fg='white', relief='flat', highlightthickness=0); m.grid(row=5, column=0)
        self.rtx = tk.BooleanVar(value=True) # RTX Super Resolution + HDR in the viewer (NVIDIA cards)
        tk.Checkbutton(self, text='RTX (sharpness + HDR)', variable=self.rtx, bg='#16213a', fg='white', selectcolor='#24416e', activebackground='#16213a',
                       font=('Segoe UI', 11)).grid(row=5, column=1)
        self.vol = tk.IntVar(value=100); self.muto = tk.BooleanVar(value=True) # parte in muto (si toglie dalla casella)
        tk.Scale(self, from_=0, to=100, orient='horizontal', label='Volume', variable=self.vol, length=230, command=lambda _: self.suono(), bg='#16213a', fg='white',
                 troughcolor='#24416e', highlightthickness=0).grid(row=6, column=0, pady=(4, 0))
        tk.Checkbutton(self, text='Mute', variable=self.muto, command=self.suono, bg='#16213a', fg='white', selectcolor='#24416e', activebackground='#16213a',
                       font=('Segoe UI', 11)).grid(row=6, column=1)
        self.due = tk.BooleanVar(value=False) # two players: Xbox = player 1, DualSense = player 2
        tk.Checkbutton(self, text='2 players (Xbox + DualSense)', variable=self.due, command=lambda: [setattr(x, 'due', self.due.get()) for x in (self.sch, self.pad) if x], bg='#16213a', fg='white', selectcolor='#24416e', activebackground='#16213a',
                       font=('Segoe UI', 11)).grid(row=7, column=0, columnspan=2)
        self.sopra = tk.BooleanVar(value=False) # the screen window stays in front of the others
        tk.Checkbutton(self, text='Always on top', variable=self.sopra, command=lambda: self.acceso() and self.sch.davanti(self.sopra.get()), bg='#16213a', fg='white', selectcolor='#24416e', activebackground='#16213a',
                       font=('Segoe UI', 11)).grid(row=8, column=0)
        self.vsync = tk.BooleanVar(value=True) # no tearing; off = for variable refresh screens
        tk.Checkbutton(self, text='V-Sync', variable=self.vsync, command=lambda: self.acceso() and self.sch.sincrono(self.vsync.get()), bg='#16213a', fg='white', selectcolor='#24416e', activebackground='#16213a',
                       font=('Segoe UI', 11)).grid(row=8, column=1)
        self.l = tk.Label(self, text='Ready', bg='#16213a', fg='#b9c7e6', font=('Segoe UI', 10), wraplength=400); self.l.grid(row=9, column=0, columnspan=2, pady=(6, 0))
        tk.Button(self, text='Quit', command=self.chiudi, width=20, height=1, font=('Segoe UI', 10), bg='#24416e', fg='white', activebackground='#35609f', relief='flat').grid(row=10, column=0, columnspan=2, pady=5)
        self.protocol('WM_DELETE_WINDOW', self.chiudi); self.after(150, self.giro)
    def livello(self): return 0 if self.muto.get() else self.vol.get()
    def suono(self):
        if self.acceso(): self.sch.volume(self.livello())
    def acceso(self): return self.sch is not None and self.sch.is_alive()
    def giro(self):
        while not self.q.empty(): self.q.get()()
        on = self.acceso(); reg = on and self.sch.rec
        if self.era_acceso and not on: self.da_riaccendere = True
        if on or not self.buio: self.da_riaccendere = False
        elif self.da_riaccendere and not self.occupato: self.fai(self.riaccendi)
        self.era_acceso = on
        if (on or self.occupato) and self.pad: self.pad.vivo = False; self.pad = None # the screen window has its own (with keyboard and mouse); files need the port
        elif not on and not (self.pad and self.pad.acceso()) and not self.occupato and not (self.sch and getattr(self.sch, 'tc', None) and self.sch.tc.is_alive()):
            from schermo import Pad; self.pad = Pad(self.linea, self.dico); self.pad.due = self.due.get()
        self.b_sch.configure(text='■  Close the screen' if on else '▶  Show the Vita')
        self.b_reg.configure(text='■  Stop recording' if reg else '●  Record', bg='#8a2433' if reg else '#24416e')
        self.after(150, self.giro)
    def dico(self, s): self.q.put(lambda: self.l.configure(text=s))
    def fai(self, f):
        if self.occupato: return self.dico('One moment, still working...')
        self.occupato = True
        def t():
            p = self.pad # the pads stop first (and let go of their buttons): files and the screen need the port
            if p: p.vivo = False; p.t.join(5)
            try: f()
            except Exception as e: self.dico('Error: %s' % e)
            self.occupato = False
        threading.Thread(target=t, daemon=True).start()
    def apri(self, m):
        from schermo import Schermo
        v, a = prepara(self.dico)
        if self.acceso(): return
        self.sch = Schermo(v, a, m, self.dico, nome, self.linea); self.sch.vol = self.livello(); self.sch.rtx = self.rtx.get(); self.sch.sopra = self.sopra.get(); self.sch.vsync = self.vsync.get(); self.sch.due = self.due.get(); self.sch.start()
        for _ in range(100):
            if self.sch.n or not self.sch.is_alive(): break
            time.sleep(.1)
        if self.sch.is_alive() and not self.buio: # the Vita's own screen goes dark while it is shown here (OLED); 'Vita screen on' lights it, closing the window too
            try:
                if 'Unknown' not in self.linea.cmd('panel off'): self.buio = True
            except Exception: pass
        self.dico('F11 full screen, F2 photo, F3 record, Esc closes. Arrows, X C S D, Q E, Enter = buttons; mouse = touch.')
    def guarda(self):
        if self.acceso(): self.sch.vivo = False; return
        m = MISURE[self.misura.get()]; self.fai(lambda: self.apri(m))
    def registra(self):
        m = MISURE[self.misura.get()]
        def f(): self.apri(m); self.sch.registra()
        self.fai(f)
    def foto(self):
        m = MISURE[self.misura.get()]
        def f():
            era = self.acceso(); self.apri(m)
            if not era: time.sleep(.5)
            self.sch.foto()
            if not era: self.sch.vivo = False
        self.fai(f)
    def cmd(self, c):
        self.fai(lambda: self.dico(self.linea.cmd(c).strip()))
    def pannello(self, si): # only the panel goes dark and the game goes on; 'screen off' (an older vitacompanion) also locks the Vita and stops the game
        def f():
            if si: self.linea.cmd('panel on'); self.linea.cmd('screen on'); self.buio = False; self.dico('Vita screen on')
            elif 'Unknown' in self.linea.cmd('panel off'): self.linea.cmd('screen off'); self.dico('Screen off, but the game stops: update vitacompanion')
            else: self.buio = True; self.dico('Vita screen off, the game goes on')
        self.fai(f)
    buio = era_acceso = da_riaccendere = False # the panel was turned off from here; the screen window was open
    def riaccendi(self): # the Vita's own screen back on, when it is no longer shown here
        if not self.buio: return
        for _ in range(5): # (the port may still be busy for a moment)
            try: self.linea.cmd('panel on'); self.buio = False; return
            except Exception: time.sleep(.4)
    def sblocca(self): # schermata di blocco: tasto PS, poi si trascina l'angolo in alto a destra verso il centro
        def f():
            c = self.linea.cmd; c('press ps'); time.sleep(.2); c('release ps'); time.sleep(1)
            x0, y0, x1, y1 = 1805, 109, 864, 653 # tocco frontale 1920x1088
            c('press front-touch 0 %d %d' % (x0, y0)); time.sleep(.08)
            for i in range(1, 13):
                c('press front-touch 0 %d %d' % (x0 + (x1 - x0) * i // 12, y0 + (y1 - y0) * i // 12)); time.sleep(.03)
            time.sleep(.08); c('release front-touch 0'); self.dico('Vita unlocked')
        self.fai(f)
    def riavvia(self):
        if messagebox.askyesno('Vita', 'Restart the Vita?'): self.ferma(); self.cmd('reboot')
    def manda(self):
        fs = filedialog.askopenfilenames(title='Files to send')
        if not fs: return
        d = simpledialog.askstring('Vita', 'Folder on the Vita:', initialvalue='ux0:data/from_pc')
        if d: self.fai(lambda: (self.linea.chiudi(), manda(fs, d, self.dico)))
    def prendi(self):
        p = simpledialog.askstring('Vita', 'File or folder on the Vita:', initialvalue='ux0:picture/SCREENSHOT')
        if p: self.fai(lambda: (self.linea.chiudi(), prendi(p, self.dico)))
    def ferma(self):
        if self.acceso(): self.sch.vivo = False; self.sch.join(6)
        if self.pad: self.pad.vivo = False; self.pad.t.join(2) # (lets go of any button still held)
    def chiudi(self): self.ferma(); self.riaccendi(); self.linea.chiudi(); self.destroy()

def crea(v, d):
    parti = d.rstrip('/').split('/')
    for i in range(1, len(parts := parti) + 1):
        x = '/'.join(parts[:i])
        if not x.endswith(':'):
            try: v.request(vcusb.STAT, x)
            except vcusb.UsbError:
                v.request(vcusb.MKDIR, x)

def manda(fs, d, dico):
    n = 0
    with vcusb.Vita() as v:
        crea(v, d)
        for f in fs:
            if os.path.isdir(f):
                base = os.path.dirname(os.path.abspath(f))
                for r, _, ff in os.walk(f):
                    q = d + '/' + os.path.relpath(r, base).replace('\\', '/'); crea(v, q)
                    for x in ff: dico('Sending ' + x); v.put(os.path.join(r, x), q + '/' + x); n += 1
            else: dico('Sending ' + os.path.basename(f)); v.put(f, d + '/' + os.path.basename(f)); n += 1
    dico('%d files sent to %s' % (n, d))

def prendi(p, dico):
    n = 0
    with vcusb.Vita() as v:
        def giu(q, l):
            nonlocal n
            if v.request(vcusb.STAT, q)[0] == 1:
                os.makedirs(l, exist_ok=True)
                for k, s, x in list(v.list(q)): giu(q.rstrip('/') + '/' + x, os.path.join(l, x))
            else: dico('Getting ' + os.path.basename(l)); v.get(q, l); n += 1
        os.makedirs(OUT, exist_ok=True); giu(p.rstrip('/'), os.path.join(OUT, p.rstrip('/').replace(':', '/').split('/')[-1]))
    dico('%d files saved in the captures folder' % n)

if __name__ == '__main__':
    # file trascinati sull'icona: li manda subito in ux0:data/da_pc
    if len(sys.argv) > 1 and sys.argv[1] != '--prova':
        r = tk.Tk(); r.withdraw()
        try: t = []; manda(sys.argv[1:], 'ux0:data/from_pc', t.append); messagebox.showinfo('Vita', t[-1])
        except Exception as e: messagebox.showerror('Vita', str(e))
    else: App().mainloop()
