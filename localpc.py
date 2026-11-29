import ctypes, ctypes.wintypes as w, sys, struct, math

PID = int(sys.argv[1])
k32 = ctypes.WinDLL('kernel32', use_last_error=True)
k32.OpenProcess.restype = w.HANDLE
k32.OpenProcess.argtypes = [w.DWORD, w.BOOL, w.DWORD]
k32.ReadProcessMemory.restype = w.BOOL
k32.ReadProcessMemory.argtypes = [w.HANDLE, ctypes.c_void_p, ctypes.c_void_p,
                                  ctypes.c_size_t, ctypes.POINTER(ctypes.c_size_t)]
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

W = q(BASE + 0x4d9e748)
SESSION = q(W + 0x38)
VIEW = q(BASE + 0x4da80d0)
VT_PC, VT_CAM, VT_PAWN = 0x31bf738, 0x31c1890, 0x31bedd8

def vt(a):
    v = q(a)
    return v - BASE if BASE <= v < MODEND else None

print("W %016x  SESSION %016x  VIEW %016x" % (W, SESSION, VIEW))

# ---- every PlayerController in the session block ----
print("\n=== session PCs ===")
pcs = []
for o in range(0, 0x3000, 8):
    c = q(SESSION + o)
    if not (0x10000 < c < 0x7fffffff0000): continue
    if vt(c) != VT_PC: continue
    cam = q(c + 0x80)
    pawn = q(c + 0x20)
    cpos = vec3(cam + 0x210) if vt(cam) == VT_CAM else (0, 0, 0)
    peye = vec3(pawn + 0x170) if vt(pawn) == VT_PAWN else (0, 0, 0)
    match = "MATCH" if (cpos != (0, 0, 0) and math.dist(cpos, peye) < 0.3) else ""
    pcs.append((c, o, cam, pawn, cpos, peye))
    print("  rec+%04x pc %016x cam %016x pawn %016x" % (o, c, cam, pawn))
    print("            campos (%7.2f,%7.2f,%6.2f)  pawneye (%7.2f,%7.2f,%6.2f)  %s"
          % (*cpos, *peye, match))

# ---- does View point at a camera / PC? ----
print("\n=== View pointer fields that resolve to a vtable ===")
for off in range(0, 0x600, 8):
    v = q(VIEW + off)
    if not (0x10000 < v < 0x7fffffff0000): continue
    t = vt(v)
    if t is None: continue
    if t in (VT_PC, VT_CAM, VT_PAWN, 0x2dc8db8):
        print("  View+%03x -> %016x vt %x" % (off, v, t))

# ---- for each PCam, check owner backpointer ----
print("\n=== cam mgr owners ===")
for c, o, cam, pawn, cpos, peye in pcs:
    if vt(cam) != VT_CAM: continue
    for off in (0x118, 0x120, 0xa8, 0xb0, 0x0):
        v = q(cam + off)
        t = vt(v) if v else None
        if t in (VT_PC, VT_CAM, VT_PAWN):
            print("  cam %016x +%03x -> %016x vt %x %s"
                  % (cam, off, v, t, "(== pc)" if v == c else ""))
