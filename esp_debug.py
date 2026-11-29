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
PC = 0
for o in range(0x600, 0x2000, 8):
    c = q(SESSION + o)
    if 0x10000 < c < 0x7fffffff0000 and q(c) == BASE + 0x31bf738 and q(c + 0x80):
        PC = c; break
if not PC:
    print("PC not found"); sys.exit(1)
PA = q(PC + 0x20)
CM = q(PC + 0x80)
VIEW = q(BASE + 0x4da80d0)
cpos = vec3(CM + 0x210)
x, y, z, wq = struct.unpack('<4f', rd(CM + 0x220, 16))
xx, yy, zz = x*x, y*y, z*z
right = (1-2*(yy+zz), 2*(x*y+z*wq), 2*(x*z-y*wq))
fwd   = (2*(x*y-z*wq), 1-2*(xx+zz), 2*(y*z+x*wq))
up    = (2*(x*z+y*wq), 2*(y*z-x*wq), 1-2*(xx+yy))
P = struct.unpack('<16f', rd(VIEW + 0x180, 64))
Wpx, Hpx = 1920.0, 1080.0
print("cam (%.3f,%.3f,%.3f) yaw %.2f pitch %.2f" %
      (cpos + (math.degrees(math.atan2(fwd[1], fwd[0])), math.degrees(math.asin(fwd[2])))))
print("P00 %.5f P11 %.5f" % (P[0], P[5]))

def proj(p):
    dx, dy, dz = p[0]-cpos[0], p[1]-cpos[1], p[2]-cpos[2]
    zv = dx*fwd[0] + dy*fwd[1] + dz*fwd[2]
    if zv <= 0.02: return None
    xv = dx*right[0] + dy*right[1] + dz*right[2]
    yv = dx*up[0] + dy*up[1] + dz*up[2]
    return ((P[0]*xv/zv*0.5+0.5)*Wpx, (1-(P[5]*yv/zv*0.5+0.5))*Hpx, zv)

# pawn enumeration, same as the overlay
VT_AICTRL = 0x317fe00
VT_PAWN   = 0x31bedd8
arr = BASE + 0x4ec5d40
pawns = []
for k in range(-16, 96):
    ctrl = arr + k*0x68
    if q(ctrl) != BASE + VT_AICTRL: continue
    p = q(ctrl + 0x20)
    if not (0x10000 < p < 0x7fffffff0000): continue
    if q(p) != BASE + VT_PAWN: continue
    pawns.append((p, "ai"))
if q(PA) == BASE + VT_PAWN:
    pawns.append((PA, "me"))

print("\npawns: %d" % len(pawns))
print("%-3s %-18s %-6s %-22s %-22s %-6s %-18s %s" %
      ("#", "pawn", "tag", "eye", "feet", "dist", "screen(head)", "world+0x1000"))
for i, (p, tag) in enumerate(pawns):
    eye = vec3(p + 0x170); feet = vec3(p + 0x1d0)
    d = math.dist(eye, cpos)
    head = (feet[0], feet[1], eye[2] + 0.12)
    bot  = (feet[0], feet[1], feet[2])
    ph = proj(head); pb = proj(bot)
    sh = ("(%7.1f,%7.1f)" % (ph[0], ph[1])) if ph else "   behind"
    wp = q(p + 0x1000)
    wtxt = ("%016x %s" % (wp, "OK" if wp == W else "OTHER-WORLD")) if wp else "null"
    print("%-3d %016x %-6s (%7.2f,%7.2f,%6.2f) (%7.2f,%7.2f,%6.2f) %6.1f %-18s %s"
          % (i, p, tag, *eye, *feet, d, sh, wtxt))
    if ph and pb:
        top, boty = min(ph[1], pb[1]), max(ph[1], pb[1])
        cx = (ph[0] + pb[0]) * 0.5
        print("      box x[%.0f..%.0f] y[%.0f..%.0f]  (w=%.0f h=%.0f)"
              % (cx-(boty-top)*0.21, cx+(boty-top)*0.21, top, boty, (boty-top)*0.42, boty-top))
print("\ncrosshair at (960,540)")
