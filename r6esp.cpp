// ---------------------------------------------------------------------------
//  r6esp.cpp -- external ImGui overlay for Rainbow Six: Siege Y3S3 (Parabellum)
//
//  Build (x64 Native Tools prompt):
//    cl /nologo /O2 /EHsc /std:c++17 /MD /I imgui /I imgui\backends r6esp.cpp ^
//       imgui\imgui.cpp imgui\imgui_draw.cpp imgui\imgui_tables.cpp ^
//       imgui\imgui_widgets.cpp imgui\backends\imgui_impl_win32.cpp ^
//       imgui\backends\imgui_impl_dx11.cpp ^
//       /Fe:r6esp.exe /link d3d11.lib dxgi.lib dwmapi.lib user32.lib gdi32.lib
//
//  Controls:  INSERT = toggle menu   (menu closed -> click-through)
//             F9     = quit
//
//  Needs admin (OpenProcess on the game).
// ---------------------------------------------------------------------------
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#define _CRT_SECURE_NO_WARNINGS

#include <windows.h>
#include <d3d11.h>
#include <dxgi1_2.h>
#include <dwmapi.h>
#include <tlhelp32.h>
#include <cstdio>
#include <cstdint>
#include <cstring>
#include <cmath>
#include <string>
#include <vector>

#include "imgui.h"
#include "imgui_impl_win32.h"
#include "imgui_impl_dx11.h"

#pragma comment(lib, "d3d11.lib")
#pragma comment(lib, "dxgi.lib")
#pragma comment(lib, "dwmapi.lib")
#pragma comment(lib, "user32.lib")
#pragma comment(lib, "gdi32.lib")

extern IMGUI_IMPL_API LRESULT ImGui_ImplWin32_WndProcHandler(HWND, UINT, WPARAM, LPARAM);

// ===========================================================================
//  offsets  (Y3S3 / Parabellum, verified live)
// ===========================================================================
namespace rva {
    constexpr uint64_t GameManager = 0x4A1D4E0;
    constexpr uint64_t World       = 0x4D9E748;
    constexpr uint64_t View        = 0x4DA80D0;

    constexpr uint64_t AICtrlArray = 0x4EC5D40;   // static array of AI controllers
    constexpr int      AICtrlStride = 0x68;
    constexpr int      AICtrlSlots  = 96;

    constexpr uint64_t VT_World    = 0x2DC8DB8;
    constexpr uint64_t VT_PC       = 0x31BF738;
    constexpr uint64_t VT_Pawn     = 0x31BEDD8;
    constexpr uint64_t VT_AICtrl   = 0x317FE00;
}

namespace off {
    constexpr uint64_t GM_World      = 0x18;
    constexpr uint64_t World_Session = 0x38;
    constexpr uint64_t PC_Pawn       = 0x20;
    constexpr uint64_t PC_Cam        = 0x80;
    constexpr uint64_t Cam_Pos       = 0x210;
    constexpr uint64_t Cam_Rot       = 0x220;
    constexpr uint64_t Pawn_Eye      = 0x170;
    constexpr uint64_t Pawn_Feet     = 0x1D0;
    constexpr uint64_t View_Proj     = 0x180;
    constexpr uint64_t Ctrl_Pawn     = 0x20;
}

// ===========================================================================
//  math
// ===========================================================================
struct Vec3 { float x, y, z; };
struct Quat { float x, y, z, w; };

static inline bool ValidPtr(uint64_t p) { return p > 0x10000 && p < 0x7FFFFFFFFFFFull; }

// ===========================================================================
//  process access
// ===========================================================================
class Proc {
public:
    bool Attach(const wchar_t* exe = L"RainbowSix.exe") {
        DWORD pid = FindPid(exe);
        if (!pid) return false;
        if (h_ && pid == pid_) return true;
        Close();
        h_ = OpenProcess(PROCESS_VM_READ | PROCESS_QUERY_INFORMATION, FALSE, pid);
        if (!h_) return false;
        pid_ = pid;
        base_ = FindBase(pid, exe);
        return base_ != 0;
    }
    void Close() { if (h_) { CloseHandle(h_); h_ = nullptr; } pid_ = 0; base_ = 0; }
    ~Proc() { Close(); }

    bool     ok()   const { return h_ != nullptr && base_ != 0; }
    DWORD    pid()  const { return pid_; }
    uint64_t base() const { return base_; }

    bool Read(uint64_t addr, void* buf, size_t n) const {
        if (!h_ || !addr) return false;
        SIZE_T got = 0;
        return ReadProcessMemory(h_, (LPCVOID)addr, buf, n, &got) && got == n;
    }
    template <class T> bool Read(uint64_t addr, T& out) const {
        return Read(addr, &out, sizeof(T));
    }
    uint64_t Ptr(uint64_t addr) const {
        uint64_t v = 0;
        Read(addr, v);
        return v;
    }

private:
    static DWORD FindPid(const wchar_t* exe) {
        HANDLE s = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
        if (s == INVALID_HANDLE_VALUE) return 0;
        PROCESSENTRY32W pe{}; pe.dwSize = sizeof(pe);
        DWORD pid = 0;
        if (Process32FirstW(s, &pe)) {
            do {
                if (_wcsicmp(pe.szExeFile, exe) == 0) { pid = pe.th32ProcessID; break; }
            } while (Process32NextW(s, &pe));
        }
        CloseHandle(s);
        return pid;
    }
    static uint64_t FindBase(DWORD pid, const wchar_t* exe) {
        HANDLE s = CreateToolhelp32Snapshot(TH32CS_SNAPMODULE | TH32CS_SNAPMODULE32, pid);
        if (s == INVALID_HANDLE_VALUE) return 0;
        MODULEENTRY32W me{}; me.dwSize = sizeof(me);
        uint64_t base = 0;
        if (Module32FirstW(s, &me)) {
            do {
                if (_wcsicmp(me.szModule, exe) == 0) { base = (uint64_t)me.modBaseAddr; break; }
            } while (Module32NextW(s, &me));
        }
        CloseHandle(s);
        return base;
    }

    HANDLE   h_ = nullptr;
    DWORD    pid_ = 0;
    uint64_t base_ = 0;
};

// ===========================================================================
//  game state
// ===========================================================================
struct GameState {
    uint64_t base = 0, world = 0, pc = 0, camMgr = 0, view = 0, myPawn = 0;
    Vec3 camPos{};
    Vec3 right{}, fwd{}, up{};
    float P[16]{};
    bool camOk = false;
};

class R6 {
public:
    Proc p;
    GameState g;
    uint64_t pawns[64]{};
    int pawnCount = 0;

    bool Attach() { return p.Attach(); }
    bool alive()  { return p.ok() && FindPidAlive(); }

    // heavy-ish: resolve the static chain.  call every ~500 ms.
    void Resolve() {
        g.base = p.base();
        g.world = p.Ptr(g.base + rva::World);
        if (p.Ptr(g.world) != g.base + rva::VT_World) g.world = 0;
        if (!g.world) return;

        // local PlayerController via the session record array
        uint64_t session = p.Ptr(g.world + off::World_Session);
        g.pc = 0;
        if (ValidPtr(session)) {
            for (uint64_t o = 0x600; o < 0x2000; o += 8) {
                uint64_t c = p.Ptr(session + o);
                if (!ValidPtr(c) || p.Ptr(c) != g.base + rva::VT_PC) continue;
                if (!p.Ptr(c + off::PC_Cam)) continue;
                g.pc = c;
                break;
            }
        }
        g.myPawn = g.pc ? p.Ptr(g.pc + off::PC_Pawn) : 0;
        g.camMgr = g.pc ? p.Ptr(g.pc + off::PC_Cam)  : 0;
        g.view   = p.Ptr(g.base + rva::View);
    }

    // cheap: per frame
    void ReadCamera() {
        g.camOk = false;
        if (!ValidPtr(g.camMgr)) return;
        Vec3 pos{};
        Quat q{};
        if (!p.Read(g.camMgr + off::Cam_Pos, pos)) return;
        if (!p.Read(g.camMgr + off::Cam_Rot, q)) return;
        if (!ValidPtr(g.view) || !p.Read(g.view + off::View_Proj, g.P, sizeof(g.P))) return;

        const float n = std::sqrt(q.x*q.x + q.y*q.y + q.z*q.z + q.w*q.w);
        if (!(n > 0.9f && n < 1.1f)) return;

        const float x = q.x, y = q.y, z = q.z, w = q.w;
        const float xx = x*x, yy = y*y, zz = z*z;
        g.camPos = pos;
        g.right = { 1-2*(yy+zz), 2*(x*y + z*w), 2*(x*z - y*w) };
        g.fwd   = { 2*(x*y - z*w), 1-2*(xx+zz), 2*(y*z + x*w) };
        g.up    = { 2*(x*z + y*w), 2*(y*z - x*w), 1-2*(xx+yy) };
        g.camOk = true;
    }

    // O(slots) pawn collection: static AI controller array + own controller
    void CollectPawns() {
        pawnCount = 0;
        const uint64_t arr = g.base + rva::AICtrlArray;
        for (int k = -16; k < rva::AICtrlSlots && pawnCount < 64; ++k) {
            const uint64_t ctrl = arr + (int64_t)k * rva::AICtrlStride;
            if (p.Ptr(ctrl) != g.base + rva::VT_AICtrl) continue;
            const uint64_t pawn = p.Ptr(ctrl + off::Ctrl_Pawn);
            if (!ValidPtr(pawn) || p.Ptr(pawn) != g.base + rva::VT_Pawn) continue;
            pawns[pawnCount++] = pawn;
        }
        if (g.myPawn && p.Ptr(g.myPawn) == g.base + rva::VT_Pawn && pawnCount < 64)
            pawns[pawnCount++] = g.myPawn;
    }

    bool Project(const Vec3& p3, float W, float H, float& sx, float& sy) const {
        const float dx = p3.x - g.camPos.x, dy = p3.y - g.camPos.y, dz = p3.z - g.camPos.z;
        const float zv = dx*g.fwd.x + dy*g.fwd.y + dz*g.fwd.z;
        if (zv <= 0.02f) return false;
        const float xv = dx*g.right.x + dy*g.right.y + dz*g.right.z;
        const float yv = dx*g.up.x    + dy*g.up.y    + dz*g.up.z;
        const float nx = g.P[0] * xv / zv;
        const float ny = g.P[5] * yv / zv;
        sx = (nx * 0.5f + 0.5f) * W;
        sy = (1.0f - (ny * 0.5f + 0.5f)) * H;
        return true;
    }

private:
    bool FindPidAlive() {
        return p.ok() && p.pid() != 0;
    }
};

// ===========================================================================
//  overlay window
// ===========================================================================
static HWND    g_hwnd = nullptr;
static bool    g_menuOpen = false;
static bool    g_running = true;
static int     g_holdSeconds = -1;

static bool    g_esp = true;
static bool    g_showDist = false;
static float   g_thick = 1.0f;
static ImVec4  g_col = ImVec4(0.15f, 0.95f, 0.90f, 1.0f);
static char    g_colHex[8] = "26F2E5";
static bool    g_dots = false;
static FILE*   g_dump = nullptr;
static const char* g_dumpPath = nullptr;

// ---- game window tracking --------------------------------------------------
struct WinCtx { DWORD pid; HWND best; LONG area; };

static BOOL CALLBACK FindGameWindow(HWND h, LPARAM lp) {
    auto* c = (WinCtx*)lp;
    DWORD pid = 0;
    GetWindowThreadProcessId(h, &pid);
    if (pid != c->pid || !IsWindowVisible(h)) return TRUE;
    RECT rc{};
    if (!GetClientRect(h, &rc)) return TRUE;
    const LONG a = (rc.right - rc.left) * (rc.bottom - rc.top);
    if (a > c->area) { c->area = a; c->best = h; }
    return TRUE;
}

static HWND FindGameWindow(DWORD pid) {
    WinCtx c{ pid, nullptr, 0 };
    EnumWindows(FindGameWindow, (LPARAM)&c);
    return c.best;
}

// ---- d3d11 ---------------------------------------------------------------
static ID3D11Device*           g_dev = nullptr;
static ID3D11DeviceContext*    g_ctx = nullptr;
static IDXGISwapChain*         g_swap = nullptr;
static ID3D11RenderTargetView* g_rtv = nullptr;
static int g_w = 1920, g_h = 1080;

static bool CreateDevice(HWND hwnd) {
    DXGI_SWAP_CHAIN_DESC sd{};
    sd.BufferCount = 2;
    sd.BufferDesc.Width  = (UINT)g_w;
    sd.BufferDesc.Height = (UINT)g_h;
    sd.BufferDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    sd.BufferDesc.RefreshRate.Numerator = 60;
    sd.BufferDesc.RefreshRate.Denominator = 1;
    sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    sd.OutputWindow = hwnd;
    sd.SampleDesc.Count = 1;
    sd.SampleDesc.Quality = 0;
    sd.Windowed = TRUE;
    sd.SwapEffect = DXGI_SWAP_EFFECT_DISCARD;

    const D3D_FEATURE_LEVEL want[] = { D3D_FEATURE_LEVEL_11_0, D3D_FEATURE_LEVEL_10_1,
                                       D3D_FEATURE_LEVEL_10_0 };
    D3D_FEATURE_LEVEL lvl{};
    HRESULT hr = D3D11CreateDeviceAndSwapChain(
        nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0, want, 3, D3D11_SDK_VERSION,
        &sd, &g_swap, &g_dev, &lvl, &g_ctx);
    if (FAILED(hr))
        hr = D3D11CreateDeviceAndSwapChain(
            nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, want, 3, D3D11_SDK_VERSION,
            &sd, &g_swap, &g_dev, &lvl, &g_ctx);
    if (FAILED(hr)) { printf("[!] D3D11CreateDeviceAndSwapChain 0x%08lX\n", hr); return false; }

    IDXGIDevice* dxgiDev = nullptr;
    if (SUCCEEDED(g_dev->QueryInterface(__uuidof(IDXGIDevice), (void**)&dxgiDev))) {
        IDXGIAdapter* adapter = nullptr;
        if (SUCCEEDED(dxgiDev->GetAdapter(&adapter))) {
            IDXGIFactory* f = nullptr;
            if (SUCCEEDED(adapter->GetParent(__uuidof(IDXGIFactory), (void**)&f))) {
                f->MakeWindowAssociation(hwnd, DXGI_MWA_NO_ALT_ENTER);
                f->Release();
            }
            adapter->Release();
        }
        dxgiDev->Release();
    }

    ID3D11Texture2D* back = nullptr;
    g_swap->GetBuffer(0, __uuidof(ID3D11Texture2D), (void**)&back);
    g_dev->CreateRenderTargetView(back, nullptr, &g_rtv);
    back->Release();
    return true;
}

static void ResizeSwapchain(int w, int h) {
    if (!g_swap || w < 1 || h < 1) return;
    if (g_rtv) { g_rtv->Release(); g_rtv = nullptr; }
    g_swap->ResizeBuffers(0, (UINT)w, (UINT)h, DXGI_FORMAT_UNKNOWN, 0);
    ID3D11Texture2D* back = nullptr;
    g_swap->GetBuffer(0, __uuidof(ID3D11Texture2D), (void**)&back);
    g_dev->CreateRenderTargetView(back, nullptr, &g_rtv);
    back->Release();
    g_w = w; g_h = h;
}

// ---- window proc ---------------------------------------------------------
static LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    if (ImGui_ImplWin32_WndProcHandler(hwnd, msg, wp, lp)) return true;
    switch (msg) {
    case WM_SIZE:
        if (g_swap && wp != SIZE_MINIMIZED) ResizeSwapchain(LOWORD(lp), HIWORD(lp));
        return 0;
    case WM_DESTROY:
        PostQuitMessage(0);
        return 0;
    case WM_SYSCOMMAND:
        if ((wp & 0xFFF0) == SC_KEYMENU) return 0;
        break;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

static void SetClickThrough(bool through) {
    LONG_PTR ex = GetWindowLongPtrW(g_hwnd, GWL_EXSTYLE);
    if (through) ex |= WS_EX_TRANSPARENT;
    else         ex &= ~WS_EX_TRANSPARENT;
    SetWindowLongPtrW(g_hwnd, GWL_EXSTYLE, ex);
    ImGui::GetIO().MouseDrawCursor = !through;
}

static void ApplyHexColor() {
    unsigned r = 0, g2 = 0, b = 0;
    if (std::sscanf(g_colHex, "%02x%02x%02x", &r, &g2, &b) == 3)
        g_col = ImVec4(r / 255.0f, g2 / 255.0f, b / 255.0f, 1.0f);
}

// ===========================================================================
//  esp draw
// ===========================================================================
static void DrawESP(R6& r6, ImDrawList* dl, int W, int H) {
    if (!r6.g.camOk) return;

    const ImU32 col    = ImGui::GetColorU32(g_col);
    const ImU32 shadow = IM_COL32(0, 0, 0, 200);
    const float thick  = g_thick;

    static DWORD lastDump = 0;
    const DWORD nowT = GetTickCount();
    if (g_dumpPath && nowT - lastDump >= 400) {
        lastDump = nowT;
        g_dump = std::fopen(g_dumpPath, "w");
        if (g_dump) {
            std::fprintf(g_dump, "cam %8.3f %8.3f %8.3f  fwd %7.3f %7.3f %7.3f  P00 %.5f P11 %.5f\n",
                         r6.g.camPos.x, r6.g.camPos.y, r6.g.camPos.z,
                         r6.g.fwd.x, r6.g.fwd.y, r6.g.fwd.z, r6.g.P[0], r6.g.P[5]);
        }
    }

    for (int i = 0; i < r6.pawnCount; ++i) {
        const uint64_t pawn = r6.pawns[i];
        if (pawn == r6.g.myPawn) continue;

        Vec3 eye{}, feet{};
        if (!r6.p.Read(pawn + off::Pawn_Eye, eye))  continue;
        if (!r6.p.Read(pawn + off::Pawn_Feet, feet)) continue;
        if (eye.x == 0 && eye.y == 0 && eye.z == 0) continue;

        // vertical box anchored on the feet, top just above the eye.
        // using eye+feet means the box follows crouch / prone automatically.
        Vec3 head{ feet.x, feet.y, eye.z + 0.12f };
        Vec3 bot { feet.x, feet.y, feet.z };

        float hx, hy, bx, by;
        if (!r6.Project(head, (float)W, (float)H, hx, hy)) continue;
        if (!r6.Project(bot,  (float)W, (float)H, bx, by)) continue;

        if (g_dump) {
            const float dx = eye.x - r6.g.camPos.x;
            const float dy = eye.y - r6.g.camPos.y;
            const float dz = eye.z - r6.g.camPos.z;
            std::fprintf(g_dump, "%016llX %8.3f %8.3f %8.3f  d=%6.2f  eye=(%7.1f,%7.1f) feet=(%7.1f,%7.1f)\n",
                         (unsigned long long)pawn, eye.x, eye.y, eye.z,
                         std::sqrt(dx*dx + dy*dy + dz*dz), hx, hy, bx, by);
        }

        if (g_dots) {
            dl->AddCircleFilled(ImVec2(hx, hy), 5.0f, IM_COL32(255, 40, 40, 255));
            dl->AddCircleFilled(ImVec2(bx, by), 5.0f, IM_COL32(40, 120, 255, 255));
            char tag[8]; std::snprintf(tag, sizeof(tag), "%d", i);
            dl->AddText(ImVec2(hx + 7, hy - 6), IM_COL32(255, 255, 0, 255), tag);
        }

        if (g_dump) {
            const float dx = eye.x - r6.g.camPos.x;
            const float dy = eye.y - r6.g.camPos.y;
            const float dz = eye.z - r6.g.camPos.z;
            std::fprintf(g_dump, "%016llX %8.3f %8.3f %8.3f  d=%6.2f  eye=(%7.1f,%7.1f) feet=(%7.1f,%7.1f)\n",
                         (unsigned long long)pawn, eye.x, eye.y, eye.z,
                         std::sqrt(dx*dx + dy*dy + dz*dz), hx, hy, bx, by);
        }

        const float top    = (hy < by) ? hy : by;
        const float bottom = (hy < by) ? by : hy;
        const float h      = bottom - top;
        if (h < 3.0f || h > (float)H * 8.0f) continue;

        const float w  = h * 0.42f;
        const float cx = (hx + bx) * 0.5f;
        const float x0 = cx - w * 0.5f, x1 = cx + w * 0.5f;

        if (x1 < 0 || x0 > W || bottom < 0 || top > H) continue;

        dl->AddRect(ImVec2(x0 - 1, top - 1), ImVec2(x1 + 1, bottom + 1), shadow, 0.0f, 0, thick + 2.0f);
        dl->AddRect(ImVec2(x0, top), ImVec2(x1, bottom), col, 0.0f, 0, thick);

        if (g_showDist) {
            const float dx = eye.x - r6.g.camPos.x;
            const float dy = eye.y - r6.g.camPos.y;
            const float dz = eye.z - r6.g.camPos.z;
            char buf[32];
            std::snprintf(buf, sizeof(buf), "%.0fm", std::sqrt(dx*dx + dy*dy + dz*dz));
            dl->AddText(ImVec2(x0, top - 15), shadow, buf);
            dl->AddText(ImVec2(x0 - 1, top - 16), col, buf);
        }
    }
}

// ===========================================================================
//  main
// ===========================================================================
int main(int argc, char** argv) {
    setvbuf(stdout, nullptr, _IONBF, 0);
    for (int i = 1; i < argc; ++i) {
        if (!std::strcmp(argv[i], "--color") && i + 1 < argc) {
            std::snprintf(g_colHex, sizeof(g_colHex), "%s", argv[++i]);
        } else if (!std::strcmp(argv[i], "--hold") && i + 1 < argc) {
            g_holdSeconds = std::atoi(argv[++i]);
        } else if (!std::strcmp(argv[i], "--thick") && i + 1 < argc) {
            g_thick = (float)std::atof(argv[++i]);
        } else if (!std::strcmp(argv[i], "--dist")) {
            g_showDist = true;
        } else if (!std::strcmp(argv[i], "--noesp")) {
            g_esp = false;
        } else if (!std::strcmp(argv[i], "--menu")) {
            g_menuOpen = true;
        } else if (!std::strcmp(argv[i], "--dots")) {
            g_dots = true;
        } else if (!std::strcmp(argv[i], "--dump") && i + 1 < argc) {
            g_dump = std::fopen(argv[++i], "w");
        }
    }
    ApplyHexColor();

    ImGui_ImplWin32_EnableDpiAwareness();

    R6 r6;
    if (!r6.Attach()) {
        printf("[!] RainbowSix.exe not found / no access (run elevated)\n");
        return 1;
    }
    printf("attached pid %lu  base %016llX\n", r6.p.pid(), (unsigned long long)r6.p.base());
    r6.Resolve();

    // find the game window and place ourselves exactly over its client area
    HWND game = FindGameWindow(r6.p.pid());
    int ox = 0, oy = 0, ow = 1920, oh = 1080;
    if (game) {
        RECT rc{}; GetClientRect(game, &rc);
        POINT tl{ 0, 0 }; ClientToScreen(game, &tl);
        ow = rc.right - rc.left; oh = rc.bottom - rc.top;
        ox = tl.x; oy = tl.y;
    }
    if (ow < 16 || oh < 16) { ow = 1920; oh = 1080; ox = oy = 0; }
    g_w = ow; g_h = oh;

    HINSTANCE hi = GetModuleHandleW(nullptr);
    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.style = CS_VREDRAW | CS_HREDRAW;
    wc.lpfnWndProc = WndProc;
    wc.hInstance = hi;
    wc.hCursor = LoadCursor(nullptr, IDC_ARROW);
    wc.lpszClassName = L"r6esp";
    RegisterClassExW(&wc);

    g_hwnd = CreateWindowExW(
        WS_EX_TOPMOST | WS_EX_TRANSPARENT | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE,
        L"r6esp", L"r6esp", WS_POPUP,
        ox, oy, ow, oh, nullptr, nullptr, hi, nullptr);
    if (!g_hwnd) { printf("[!] CreateWindowEx failed %lu\n", GetLastError()); return 1; }

    if (!CreateDevice(g_hwnd)) return 1;

    // per-pixel alpha through DWM
    MARGINS m{ -1, -1, -1, -1 };
    DwmExtendFrameIntoClientArea(g_hwnd, &m);

    ShowWindow(g_hwnd, SW_SHOW);
    SetWindowPos(g_hwnd, HWND_TOPMOST, ox, oy, ow, oh, SWP_NOACTIVATE | SWP_SHOWWINDOW);

    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.LogFilename = nullptr;
    ImGui::StyleColorsDark();
    ImGui::GetStyle().WindowRounding = 6.0f;
    ImGui::GetStyle().FrameRounding = 4.0f;
    ImGui_ImplWin32_Init(g_hwnd);
    ImGui_ImplDX11_Init(g_dev, g_ctx);
    SetClickThrough(!g_menuOpen);

    printf("overlay %dx%d at (%d,%d)   INSERT=menu  F9=quit\n", ow, oh, ox, oy);

    const DWORD startTick = GetTickCount();
    DWORD lastResolve = 0, lastReposition = 0;
    bool insertDown = false, f9Down = false;
    float fps = 0.0f;
    DWORD fpsTick = GetTickCount();
    int   fpsFrames = 0;

    while (g_running) {
        MSG msg;
        while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
            if (msg.message == WM_QUIT) g_running = false;
        }
        if (!g_running) break;

        // ---- hotkeys (poll, no focus needed) ----
        const bool ins = (GetAsyncKeyState(VK_INSERT) & 0x8000) != 0;
        if (ins && !insertDown) { g_menuOpen = !g_menuOpen; SetClickThrough(!g_menuOpen); }
        insertDown = ins;

        const bool f9 = (GetAsyncKeyState(VK_F9) & 0x8000) != 0;
        if (f9 && !f9Down) g_running = false;
        f9Down = f9;

        // ---- game state ----
        const DWORD now = GetTickCount();
        if (now - lastResolve > 500) {
            lastResolve = now;
            if (!r6.p.ok()) r6.Attach();
            r6.Resolve();
        }
        r6.ReadCamera();
        if (r6.g.base) r6.CollectPawns();

        // ---- keep overlay glued to the game window ----
        if (now - lastReposition > 1000) {
            lastReposition = now;
            HWND gw = FindGameWindow(r6.p.pid());
            if (gw) {
                RECT rc{}; GetClientRect(gw, &rc);
                POINT tl{ 0, 0 }; ClientToScreen(gw, &tl);
                const int w = rc.right - rc.left, h = rc.bottom - rc.top;
                if (w > 16 && h > 16) {
                    if (w != g_w || h != g_h) ResizeSwapchain(w, h);
                    SetWindowPos(g_hwnd, HWND_TOPMOST, tl.x, tl.y, w, h, SWP_NOACTIVATE);
                }
            }
            printf("players %d  cam %s  pos (%.2f, %.2f, %.2f)\n",
                   r6.pawnCount, r6.g.camOk ? "ok" : "--",
                   r6.g.camPos.x, r6.g.camPos.y, r6.g.camPos.z);
        }

        // ---- render ----
        ImGui_ImplDX11_NewFrame();
        ImGui_ImplWin32_NewFrame();
        ImGui::NewFrame();

        ImDrawList* bg = ImGui::GetBackgroundDrawList();
        if (g_esp) DrawESP(r6, bg, g_w, g_h);

        if (g_menuOpen) {
            ImGui::SetNextWindowPos(ImVec2(20, 20), ImGuiCond_FirstUseEver);
            ImGui::SetNextWindowSize(ImVec2(260, 0), ImGuiCond_FirstUseEver);
            ImGui::Begin("r6 esp", &g_menuOpen, ImGuiWindowFlags_AlwaysAutoResize);
            ImGui::Text("pid %lu   base %llX", r6.p.pid(), (unsigned long long)r6.p.base());
            ImGui::Text("players %d   cam %s", r6.pawnCount, r6.g.camOk ? "ok" : "--");
            ImGui::Text("pos %.1f %.1f %.1f", r6.g.camPos.x, r6.g.camPos.y, r6.g.camPos.z);
            ImGui::Text("fps %.0f", fps);
            ImGui::Separator();
            ImGui::Checkbox("esp", &g_esp);
            ImGui::Checkbox("distance", &g_showDist);
            ImGui::SliderFloat("thickness", &g_thick, 1.0f, 4.0f, "%.1f");
            if (ImGui::ColorEdit3("color", (float*)&g_col, ImGuiColorEditFlags_NoInputs)) {
                std::snprintf(g_colHex, sizeof(g_colHex), "%02X%02X%02X",
                              (int)(g_col.x * 255), (int)(g_col.y * 255), (int)(g_col.z * 255));
            }
            ImGui::Separator();
            ImGui::TextDisabled("INSERT menu / F9 quit");
            ImGui::End();
        }

        ImGui::Render();
        const float clear[4] = { 0.0f, 0.0f, 0.0f, 0.0f };
        g_ctx->OMSetRenderTargets(1, &g_rtv, nullptr);
        g_ctx->ClearRenderTargetView(g_rtv, clear);
        ImGui_ImplDX11_RenderDrawData(ImGui::GetDrawData());
        g_swap->Present(1, 0);

        // ---- fps ----
        ++fpsFrames;
        if (now - fpsTick >= 500) {
            fps = fpsFrames * 1000.0f / (float)(now - fpsTick);
            fpsFrames = 0; fpsTick = now;
        }

        if (g_holdSeconds > 0 && (int)((now - startTick) / 1000) >= g_holdSeconds)
            g_running = false;

        Sleep(1);
    }

    ImGui_ImplDX11_Shutdown();
    ImGui_ImplWin32_Shutdown();
    ImGui::DestroyContext();
    if (g_rtv) g_rtv->Release();
    if (g_swap) g_swap->Release();
    if (g_ctx) g_ctx->Release();
    if (g_dev) g_dev->Release();
    DestroyWindow(g_hwnd);
    return 0;
}
