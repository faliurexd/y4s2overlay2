import ctypes, ctypes.wintypes as w, sys, struct, math

PID = int(sys.argv[1])
k32 = ctypes.WinDLL('kernel32', use_last_error=True)
k32.OpenProcess.restype = w.HANDLE
k32.OpenProcess.argtypes = [w.DWORD, w.BOOL, w.DWORD]
k32.ReadProcessMemory.restype = w.BOOL
k32.ReadProcessMemory.argtypes = [w.HANDLE, ctypes.c_void_p, ctypes.c_void_p,
                                  ctypes.c_size_t, ctypes.POINTER(ctypes.c_size_t)]
class MBI(ctypes.Structure):
    _fields_ = [("BaseAddress", ctypes.c_void_p), ("AllocationBase", ctypes.c_void_p),
                ("AllocationProtect", w.DWORD), ("__a1", w.DWORD),
                ("RegionSize", ctypes.c_size_t), ("State", w.DWORD),
                ("Protect", w.DWORD), ("Type", w.DWORD), ("__a2", w.DWORD)]
k32.VirtualQueryEx.restype = ctypes.c_size_t
k32.VirtualQueryEx.argtypes = [w.HANDLE, ctypes.c_void_p, ctypes.POINTER(MBI), ctypes.c_size_t]
class ME32(ctypes.Structure):
    _fields_ = [("dwSize", w.DWORD), ("th32ModuleID", w.DWORD), ("th32ProcessID", w.DWORD),
                ("GlblcntUsage", w.DWORD), ("ProccntUsage", w.DWORD), ("modBaseAddr", ctypes.c_void_p),
                ("modBaseSize", w.DWORD), ("hModule", w.HMODULE), ("szModule", ctypes.c_char*256),
                ("szExePath", ctypes.c_char*260)]
snap = k32.CreateToolhelp32Snapshot(0x8 | 0x10, PID); me = ME32(); me.dwSize = ctypes.sizeof(ME32)
BASE = 0
if k32.Module32First(snap, ctypes.byref(me)):
    while True:
        if me.szModule.decode().lower().endswith('.exe'):
            BASE = me.modBaseAddr or 0; break
        if not k32.Module32Next(snap, ctypes.byref(me)): break
k32.CloseHandle(snap)
MODEND = BASE + 0x8efc000
h = k32.OpenProcess(0x400 | 0x10, False, PID)

def rd(a, n):
    b = (ctypes.c_char * n)(); g = ctypes.c_size_t(0)
    if not k32.ReadProcessMemory(h, ctypes.c_void_p(a), b, n, ctypes.byref(g)): return b''
    return b.raw[:g.value]
def q(a):
    b = rd(a, 8)
    return struct.unpack('<Q', b)[0] if len(b) == 8 else 0
def vec3(a, off=0):
    b = rd(a + off, 12)
    return struct.unpack('<3f', b) if len(b) == 12 else (0.0, 0.0, 0.0)

def regions():
    out = []; addr = 0
    while addr < 0x7fffffff0000:
        mbi = MBI()
        if k32.VirtualQueryEx(h, ctypes.c_void_p(addr), ctypes.byref(mbi), ctypes.sizeof(mbi)) == 0: break
        b = mbi.BaseAddress or 0; s = mbi.RegionSize
        if (mbi.State == 0x1000 and (mbi.Protect & 0x100) == 0 and (mbi.Protect & 0x01) == 0
                and s <= 256*1024*1024):
            out.append((b, s))
        addr = b + s if b + s > addr else addr + 0x1000
    return out

W = q(BASE + 0x4d9e748)
SESSION = q(W + 0x38)
PC = 0
for o in range(0x600, 0x2000, 8):
    c = q(SESSION + o)
    if 0x10000 < c < 0x7fffffff0000 and q(c) == BASE + 0x31bf738 and q(c + 0x80):
        PC = c; break
PA = q(PC + 0x20)
CM = q(PC + 0x80)
cpos = vec3(CM + 0x210)
print("W %016x  PC %016x  me %016x  cam (%.2f,%.2f,%.2f)" % (W, PC, PA, *cpos))

# ---- 1. every Pawn instance anywhere ----
pat = struct.pack('<Q', BASE + 0x31bedd8)
found = []
for b, s in regions():
    buf = rd(b, s)
    i = buf.find(pat)
    while i >= 0:
        if i % 8 == 0:
            found.append(b + i)
        i = buf.find(pat, i + 1)
print("\nPawn instances (heap+module): %d" % len(found))

# ---- 2. AI controller array walk ----
arr = BASE + 0x4ec5d40
arrwalk = set()
for k in range(-16, 96):
    ctrl = arr + k*0x68
    if q(ctrl) != BASE + 0x317fe00: continue
    p = q(ctrl + 0x20)
    if 0x10000 < p < 0x7fffffff0000 and q(p) == BASE + 0x31bedd8:
        arrwalk.add(p)
print("AI-controller array pawns: %d" % len(arrwalk))

# ---- 3. whole module scan for embedded AI controllers ----
modblob = rd(BASE + 0x1000, 0x8efc000 - 0x1000)
needle = struct.pack('<Q', BASE + 0x317fe00)
hits = []
i = modblob.find(needle)
while i >= 0:
    hits.append(0x1000 + i)
    i = modblob.find(needle, i + 1)
print("embedded AI controllers in module image: %d  rvas %s"
      % (len(hits), ", ".join("%x" % a for a in hits[:24])))

# ---- 4. classify every pawn ----
print("\n%-3s %-18s %-8s %-24s %-22s %-7s %-8s %s" %
      ("#", "pawn", "inArr", "eye", "feet", "dist", "worldOK", "class"))
rows = []
for p in found:
    eye = vec3(p + 0x170); feet = vec3(p + 0x1d0)
    wp = q(p + 0x1000)
    d = math.dist(eye, cpos) if eye != (0, 0, 0) else 9e9
    rows.append((d, p, eye, feet, wp, p in arrwalk))
rows.sort()
for d, p, eye, feet, wp, inarr in rows:
    tag = "ME" if p == PA else ("arr" if inarr else "MISS")
    print("%-8s %016x %-8s (%7.2f,%7.2f,%6.2f) (%7.2f,%7.2f,%6.2f) %7.1f %-8s %s"
          % (tag, p, "yes" if inarr else "no", *eye, *feet, d,
             "ok" if wp == W else ("null" if wp == 0 else "other"), ""))
