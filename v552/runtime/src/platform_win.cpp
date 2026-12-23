// Windows host: memory, threads, time, files, the game window (F11 / Alt+Enter fullscreen), XInput + keyboard,
// XAudio2, the Vulkan loader and win32 surface, crash handler, hardware watchpoints (NX_WATCH) and main().
#include <algorithm>
#include <cctype>
#include <atomic>
#include <mutex>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <cwchar>
#include <filesystem>
#include <thread>

#include <windows.h>
#include <psapi.h>
#include <xaudio2.h>
#include <xinput.h>

#define VK_NO_PROTOTYPES
#define VK_USE_PLATFORM_WIN32_KHR
#include <vulkan/vulkan.h>

#include <nx/game.h>
#include <nx/runtime.h>
#include <nx/mesh_failure_capture.h>

#include "kernel.h"
#include "nvn/nvn_shader_progress.h"
#include "nvn/nvn_shader_warmup.h"
#include "nvn/pipeline_preparation.h"
#include "host_aes128.h"
#include "platform.h"
#include "display_settings.h"
#include "pc_input_bindings.h"
#include "recomp_paths.h"
#include "mouse_gyro.h"
#include "mouse_auto_capture.h"
#include "mouse_pointer_fallback.h"
#include "mouse_cursor_clip.h"
#include "switch_pro_win.h"
#include "timer_win.h"  // PATCH-TIMER-RESOLUTION

namespace nx::nvn { void save_pipeline_cache_on_exit(); }

namespace nx {
namespace {
// While this file's statics initialise, before anything sleeps. Without it every sleep_for() rounds up to 15.6 ms.
struct RaiseTimerOnce {
    RaiseTimerOnce() { plat::raise_timer_resolution(); }
} g_raise_timer_once;
}  // namespace

HWND g_window = nullptr;
void boot();
}  // namespace nx

namespace nx::plat {

// ---- memory ---------------------------------------------------------------------------------------------------

bool reserve(uint64_t addr, uint64_t size) {
    void* p = VirtualAlloc(reinterpret_cast<void*>(addr), size, MEM_RESERVE, PAGE_NOACCESS);
    if (!p) {
        nx::log("win: reserve %llx..%llx (%llu MB) failed: error %lu", (unsigned long long)addr,
                (unsigned long long)(addr + size), (unsigned long long)(size >> 20), GetLastError());
        return false;
    }
    return true;
}

bool commit(uint64_t addr, uint64_t size) {
    uint64_t a = addr & ~0xFFFull, e = (addr + size + 0xFFF) & ~0xFFFull;
    void* p = VirtualAlloc(reinterpret_cast<void*>(a), e - a, MEM_COMMIT, PAGE_READWRITE);
    if (!p) {
        // "Make [addr, addr+size) read/write" must work even when nothing is reserved there yet -- the loader
        // commits module memory without a preceding reserve (platform_linux.cpp's comment), and MEM_COMMIT alone
        // then fails with ERROR_INVALID_ADDRESS (487). Reserve and commit in one step, as MAP_FIXED does there.
        DWORD first = GetLastError();
        p = VirtualAlloc(reinterpret_cast<void*>(a), e - a, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
        if (p) return true;
        MEMORYSTATUSEX ms{sizeof(ms)};
        GlobalMemoryStatusEx(&ms);
        nx::log("win: commit %llx..%llx (%llu MB) failed: commit error %lu, reserve+commit error %lu (headroom %llu MB of %llu MB)",
                (unsigned long long)a, (unsigned long long)e, (unsigned long long)((e - a) >> 20), (unsigned long)first,
                GetLastError(), (unsigned long long)(ms.ullAvailPageFile >> 20),
                (unsigned long long)(ms.ullTotalPageFile >> 20));
        return false;
    }
    return true;
}

void decommit(uint64_t addr, uint64_t size) { VirtualFree(reinterpret_cast<void*>(addr), size, MEM_DECOMMIT); }

// ---- threads and time -----------------------------------------------------------------------------------------

struct ThreadStart {
    ThreadFn fn;
    void* arg;
};

static DWORD WINAPI thread_entry(void* p) {
    ThreadStart s = *static_cast<ThreadStart*>(p);
    delete static_cast<ThreadStart*>(p);
    s.fn(s.arg);
    return 0;
}

void start_thread(ThreadFn fn, void* arg, size_t stack_size) {
    CreateThread(nullptr, stack_size, thread_entry, new ThreadStart{fn, arg}, STACK_SIZE_PARAM_IS_A_RESERVATION,
                 nullptr);
}

void exit_thread() { ExitThread(0); }
void exit_process(int code) { ExitProcess(UINT(code)); }
void sleep_ns(int64_t ns) { std::this_thread::sleep_for(std::chrono::nanoseconds(ns)); }
void yield() { SwitchToThread(); }
void set_thread_name(const char* name) {
    // A debugger (and crash reports) then tell the runtime's own threads from the game's: SetThreadDescription is
    // GetProcAddress'd (it does not exist before Windows 10 1607, where this is a no-op).
    using SetDesc = HRESULT(WINAPI*)(HANDLE, PCWSTR);
    static SetDesc set_desc = [] {
        return reinterpret_cast<SetDesc>(
            reinterpret_cast<void*>(GetProcAddress(GetModuleHandleW(L"kernel32.dll"), "SetThreadDescription")));
    }();
    if (!set_desc || !name) return;
    wchar_t wide[64];
    int n = MultiByteToWideChar(CP_UTF8, 0, name, -1, wide, 64);
    if (n > 0) set_desc(GetCurrentThread(), wide);
}

float default_render_scale() { return 1.0f; }
void release_window(void*) {}
uint64_t window_generation() { return 1; }
void audio_pause(bool) {}

std::string setting(const std::string& key) {
    std::string env = "NX_";
    for (char ch : key) env += char(std::toupper(static_cast<unsigned char>(ch)));
    const char* v = std::getenv(env.c_str());
    return v ? v : "";
}
int64_t current_thread_id() { return int64_t(GetCurrentThreadId()); }
// profile() lives in profile_win.cpp (PATCH-HOST-PROFILE).

// PATCH-CPU-ACCOUNTING: kernel + user time of every thread in the process. GetProcessTimes is exact (100 ns units),
// so a caller comparing it over a wall-clock interval measures how many cores the process really used.
bool process_cpu_100ns(uint64_t& out) {
    FILETIME c, e, k, u;
    if (!GetProcessTimes(GetCurrentProcess(), &c, &e, &k, &u)) return false;
    out = (uint64_t(k.dwHighDateTime) << 32 | k.dwLowDateTime) + (uint64_t(u.dwHighDateTime) << 32 | u.dwLowDateTime);
    return true;
}

uint64_t monotonic_ns() {
    static const LARGE_INTEGER f = [] {
        LARGE_INTEGER x;
        QueryPerformanceFrequency(&x);
        return x;
    }();
    LARGE_INTEGER t;
    QueryPerformanceCounter(&t);
    return uint64_t(double(t.QuadPart) * 1e9 / double(f.QuadPart));
}

// ---- files and output -----------------------------------------------------------------------------------------

FILE* fopen_utf8(const std::string& path, const char* mode) {
    std::wstring wp = std::filesystem::u8path(path).wstring();
    std::wstring wm(mode, mode + std::strlen(mode));
    return _wfopen(wp.c_str(), wm.c_str());
}
int64_t ftell64(FILE* f) { return _ftelli64(f); }
int fseek64(FILE* f, int64_t off, int origin) { return _fseeki64(f, off, origin); }
uint64_t read_at(FILE* f, int64_t off, void* buf, uint64_t size) {
    if (!f || off < 0 || (!buf && size)) return 0;
    _lock_file(f);  // seek + read as one step for this FILE
    if (_fseeki64_nolock(f, off, SEEK_SET) != 0) {
        _unlock_file(f);
        return 0;
    }
    uint64_t n = _fread_nolock(buf, 1, size, f);
    _unlock_file(f);
    return n;
}

std::atomic<uint64_t> g_log_pos{0};  // bytes log_line has written (log_pos, platform.h)

bool make_dirs(const std::string& path) {
    std::error_code ec;
    std::filesystem::create_directories(std::filesystem::u8path(path), ec);
    return !ec;
}

void log_line(const char* line) {  // atomic per line: the game's threads and the replay threads share stderr
    static std::mutex m;
    // PATCH-LOG-BURST / PATCH-LOG-SLOW: a thread spending whole cores inside ZwWriteFile is not a guest spin. Count
    // lines per second (a flooded log hides the guest's own progress) and time the write itself: a single fprintf +
    // fflush taking tens of milliseconds names stderr as the slow part. NX_LOG_BURST=1.
    static const bool burst = std::getenv("NX_LOG_BURST") != nullptr;
    static std::atomic<uint64_t> n{0};
    static std::atomic<uint64_t> last_report{0}, last_count{0};
    uint64_t seen = ++n;
    if (burst) {
        uint64_t now0 = plat::monotonic_ns();
        uint64_t prev = last_report.load();
        if (now0 - prev >= 1'000'000'000ull && last_report.compare_exchange_strong(prev, now0)) {
            uint64_t before = last_count.exchange(seen);
            if (seen - before > 200) std::fprintf(stderr, "log: %llu lines in the last second\n",
                                                   (unsigned long long)(seen - before));
        }
    }
    const uint64_t t0 = plat::monotonic_ns();
    {
        std::lock_guard lk(m);
        std::fprintf(stderr, "%s\n", line);
        std::fflush(stderr);
        g_log_pos += std::strlen(line) + 1;
    }
    const uint64_t dt = plat::monotonic_ns() - t0;
    if (dt > 200'000'000ull)
        std::fprintf(stderr, "log: one line took %.1f ms to write\n", double(dt) / 1e6);
}

uint64_t log_pos() { return g_log_pos.load(); }

std::string data_root() {
    const char* r = std::getenv("NX_DATA_ROOT");
    return r ? r : nx::game::kInfo.pc_data_root;
}

// ---- window ---------------------------------------------------------------------------------------------------

static std::wstring widen(const char* s) { return std::wstring(s, s + std::strlen(s)); }  // ASCII titles
// The game renders its swapchain at the render resolution; the window can be any size (the compositor scales).

static constexpr DWORD kWindowed = WS_OVERLAPPEDWINDOW | WS_VISIBLE;
static bool g_fullscreen = false;
static WINDOWPLACEMENT g_placement{sizeof(WINDOWPLACEMENT)};

static void toggle_fullscreen(HWND h) {
    if (!g_fullscreen) {
        MONITORINFO mi{sizeof mi};
        GetWindowPlacement(h, &g_placement);
        GetMonitorInfoW(MonitorFromWindow(h, MONITOR_DEFAULTTOPRIMARY), &mi);
        SetWindowLongW(h, GWL_STYLE, WS_POPUP | WS_VISIBLE);
        SetWindowPos(h, HWND_TOP, mi.rcMonitor.left, mi.rcMonitor.top, mi.rcMonitor.right - mi.rcMonitor.left,
                     mi.rcMonitor.bottom - mi.rcMonitor.top, SWP_FRAMECHANGED);
    } else {
        SetWindowLongW(h, GWL_STYLE, kWindowed);
        SetWindowPlacement(h, &g_placement);
        SetWindowPos(h, nullptr, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_FRAMECHANGED);
    }
    g_fullscreen = !g_fullscreen;
}

// ---- FPS overlay ----------------------------------------------------------------------------------------------
// A small owned, click-through window is composed above the Vulkan surface. Only
// the window thread draws text, at 4 Hz; the render thread updates a few counters.
struct FpsCounters {
    std::atomic<uint64_t> frames{0}, last_ns{0}, peak_ns{0};
    void presented(uint64_t now) {
        const uint64_t previous = last_ns.exchange(now, std::memory_order_relaxed);
        if (previous && now >= previous) {
            const uint64_t gap = now - previous;
            uint64_t peak = peak_ns.load(std::memory_order_relaxed);
            while (peak < gap && !peak_ns.compare_exchange_weak(peak, gap, std::memory_order_relaxed)) {}
        }
        frames.fetch_add(1, std::memory_order_release);
    }
};
static FpsCounters g_fps_counters;
void fps_presented(uint64_t now) { g_fps_counters.presented(now); }

static constexpr UINT_PTR kFpsTimer = 0x535032;
static HWND g_fps_window = nullptr;
static HFONT g_fps_font = nullptr;
static UINT g_fps_dpi = 0;
static bool g_fps_enabled = true;
static wchar_t g_fps_text[384] = L"FPS: --\nFrame: -- ms";

static void fps_overlay_position() {
    if (!g_fps_window) return;
    if (!g_fps_enabled || !g_window || !IsWindowVisible(g_window) || IsIconic(g_window) ||
        GetForegroundWindow() != g_window) {
        ShowWindow(g_fps_window, SW_HIDE);
        return;
    }
    const UINT dpi = std::max<UINT>(96, GetDpiForWindow(g_window));
    if (dpi != g_fps_dpi) {
        if (g_fps_font) DeleteObject(g_fps_font);
        g_fps_font = CreateFontW(-MulDiv(16, dpi, 96), 0, 0, 0, FW_SEMIBOLD, FALSE, FALSE, FALSE,
                                DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                                CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_MODERN, L"Consolas");
        g_fps_dpi = dpi;
    }
    POINT point{MulDiv(8, dpi, 96), MulDiv(8, dpi, 96)};
    ClientToScreen(g_window, &point);
    SetWindowPos(g_fps_window, HWND_TOP, point.x, point.y, MulDiv(480, dpi, 96), MulDiv(130, dpi, 96),
                 SWP_NOACTIVATE | SWP_SHOWWINDOW);
}

double memory_limit_gb(const char* env); // memguard_win.cpp: same limit parsing as the safety guard
double memory_free_floor_gb(const char* env);
static void fps_overlay_memory() {
    // The existing window timer refreshes at4Hz, independent of Vulkan presents.
    // Query only aggregate counters on this UI thread, never scan address space.
    static const double limit = memory_limit_gb(std::getenv("NX_MEM_LIMIT_GB"));
    static const double floor = memory_free_floor_gb(std::getenv("NX_MIN_FREE_GB"));
    PROCESS_MEMORY_COUNTERS_EX memory{};
    memory.cb = sizeof memory;
    MEMORYSTATUSEX system{sizeof system};
    wchar_t usage[32] = L"--", free[32] = L"--";
    if (GetProcessMemoryInfo(GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&memory), sizeof memory))
        std::swprintf(usage, std::size(usage), L"%.2f", double(memory.PrivateUsage) / double(1ull << 30));
    if (GlobalMemoryStatusEx(&system))
        std::swprintf(free, std::size(free), L"%.2f", double(system.ullAvailPhys) / double(1ull << 30));
    const size_t used = std::wcslen(g_fps_text);
    std::swprintf(g_fps_text + used, std::size(g_fps_text) - used,
        L"\nRAM private: %ls / %.1f GiB\nSystem free: %ls GiB | floor %.1f", usage, limit, free, floor);
}

static void fps_overlay_tick() {
    static uint64_t previous_ns = 0, previous_frames = 0;
    const uint64_t now = monotonic_ns();
    const uint64_t frames = g_fps_counters.frames.load(std::memory_order_acquire);
    const uint64_t last = g_fps_counters.last_ns.load(std::memory_order_relaxed);
    uint64_t peak = g_fps_counters.peak_ns.exchange(0, std::memory_order_relaxed);
    if (last && now >= last) peak = std::max(peak, now - last); // A stall is visible before the next present.
    if (!previous_ns) std::wcscpy(g_fps_text, L"FPS: --\nFrame: -- ms");
    if (previous_ns && now > previous_ns) {
        const uint64_t count = frames - previous_frames;
        const double fps = double(count) * 1e9 / double(now - previous_ns);
        if (count)
            std::swprintf(g_fps_text, sizeof g_fps_text / sizeof *g_fps_text,
                          L"%.1f FPS\n%.1f ms | peak %.1f ms", fps,
                          double(now - previous_ns) / double(count) / 1e6, double(peak) / 1e6);
        else
            std::swprintf(g_fps_text, sizeof g_fps_text / sizeof *g_fps_text,
                          L"0.0 FPS\nFrame stalled | %.0f ms", double(peak) / 1e6);
    }
    const size_t used = std::wcslen(g_fps_text);
    nx::nvn::format_shader_progress(g_fps_text + used, std::size(g_fps_text) - used, nx::nvn::shader_compile_stats());
    fps_overlay_memory();
    previous_ns = now, previous_frames = frames;
    fps_overlay_position();
    if (g_fps_window && IsWindowVisible(g_fps_window)) InvalidateRect(g_fps_window, nullptr, FALSE);
}

static LRESULT CALLBACK fps_overlay_proc(HWND h, UINT msg, WPARAM w, LPARAM l) {
    switch (msg) {
        case WM_NCHITTEST: return HTTRANSPARENT;
        case WM_MOUSEACTIVATE: return MA_NOACTIVATE;
        case WM_ERASEBKGND: return 1;
        case WM_PAINT: {
            PAINTSTRUCT paint{};
            HDC dc = BeginPaint(h, &paint);
            RECT rect{}; GetClientRect(h, &rect);
            FillRect(dc, &rect, static_cast<HBRUSH>(GetStockObject(BLACK_BRUSH)));
            SetBkMode(dc, TRANSPARENT);
            SetTextColor(dc, RGB(225, 255, 225));
            HGDIOBJ previous = g_fps_font ? SelectObject(dc, g_fps_font) : nullptr;
            const int padding = MulDiv(7, g_fps_dpi ? g_fps_dpi : 96, 96);
            rect.left += padding, rect.top += padding;
            DrawTextW(dc, g_fps_text, -1, &rect, DT_LEFT | DT_NOPREFIX);
            if (previous) SelectObject(dc, previous);
            EndPaint(h, &paint);
            return 0;
        }
    }
    return DefWindowProcW(h, msg, w, l);
}

static void fps_overlay_create(HWND owner) {
    if (headless()) return;
    WNDCLASSW wc{};
    wc.lpfnWndProc = fps_overlay_proc;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.lpszClassName = L"Sp2RecompFpsOverlay";
    RegisterClassW(&wc);
    g_fps_window = CreateWindowExW(WS_EX_LAYERED | WS_EX_TRANSPARENT | WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW,
                                  wc.lpszClassName, L"Performance", WS_POPUP, 0, 0, 480, 130,
                                  owner, nullptr, wc.hInstance, nullptr);
    if (!g_fps_window) return;
    SetLayeredWindowAttributes(g_fps_window, 0, 225, LWA_ALPHA);
    SetTimer(owner, kFpsTimer, 250, nullptr);
    fps_overlay_tick();
}

// ---- mouse look -------------------------------------------------------------------------------------------------
// Mouse aim captures automatically while focused, outside the settings panel.
// NX_MOUSE_GYRO=0 retains the former right-stick mapping and native Pro gyro.
std::atomic<bool> g_mouse_capture{false};
MouseAutoCapture g_mouse_auto; // window thread only
MouseCursorClip g_mouse_clip;
std::atomic<int32_t> g_mouse_dx{0}, g_mouse_dy{0};
POINT g_mouse_last{};
bool g_mouse_have_last = false;
static bool g_raw_mouse = false;
static constexpr UINT_PTR kMousePointerTimer = 0x535033;
static MousePointerFallback g_mouse_pointer_fallback;
static bool g_mouse_pointer_timer = false;
static bool g_invert_mouse_x = false; // Window thread only.
static bool g_invert_mouse_y = false; // Window thread only.

static bool trace_mouse_input() {
    static const bool enabled = std::getenv("SP2_TRACE_MOUSE") != nullptr || std::getenv("NX_TRACE_MOUSE") != nullptr;
    return enabled;
}

static std::atomic<bool>& mouse_enabled() {
    static std::atomic<bool> on = [] {
        const char* e = std::getenv("NX_MOUSE");
        return !(e && e[0] == '0');
    }();
    return on;
}
static bool mouse_on() { return mouse_enabled().load(); }

static std::atomic<double>& mouse_stick_sensitivity() {
    static std::atomic<double> s = [] {
        const char* e = std::getenv("NX_MOUSE_SENS");
        const double value = e && *e ? std::atof(e) : 1.0;
        return std::isfinite(value) && value > 0 && value <= 10 ? value : 1.0;
    }();
    return s;
}

static bool mouse_gyro_on() {
    static const bool on = [] {
        const char* e = std::getenv("NX_MOUSE_GYRO");
        return e ? std::atoi(e)!=0 : std::strcmp(nx::game::kInfo.id,"sp2")==0;
    }();
    return mouse_on() && on;
}
static double& mouse_gyro_sens() {
    static double value = [] {
        const char* e=std::getenv("NX_MOUSE_GYRO_SENS");
        double v=e ? std::atof(e) : 0.03; // degrees per pixel
        return std::isfinite(v) && v>0 && v<=10 ? v : 0.03;
    }();
    return value;
}
static std::mutex g_mouse_motion_mutex;
static MouseGyro g_mouse_motion;
static constexpr uint64_t kCameraInputTimeout = 160'000'000;
static uint64_t g_camera_update = 0;
static uint64_t g_camera_mouse_time = 0;
static double g_camera_mouse_x = 0, g_camera_mouse_y = 0;

bool take_direct_mouse_aim(double& yaw, double& pitch) {
    static const bool enabled = [] {
        const char* mode = std::getenv("NX_MOUSE_DIRECT");
        return !mode || mode[0] != '0';
    }();
    if (!enabled) return false;
    std::lock_guard lock(g_mouse_motion_mutex);
    if (!g_mouse_capture.load() || nx::display::settings().panel_open.load()) return false;
    const uint64_t now = monotonic_ns();
    if (now - g_camera_update >= kCameraInputTimeout) {
        g_mouse_dx.store(0, std::memory_order_relaxed);
        g_mouse_dy.store(0, std::memory_order_relaxed);
    }
    g_camera_update = now;
    const double degrees_per_count = 0.22 * mouse_stick_sensitivity().load();
    const bool fresh = now - g_camera_mouse_time < kCameraInputTimeout;
    yaw = fresh ? -g_camera_mouse_x * degrees_per_count * 0.017453292519943295 : 0;
    pitch = fresh ? -g_camera_mouse_y * degrees_per_count : 0;
    g_camera_mouse_x = g_camera_mouse_y = 0;
    if (yaw == 0 && pitch == 0) return false;
    static bool reported = false;
    if (!reported) {
        log("mouse: direct player camera input active");
        reported = true;
    }
    return true;
}

static void mouse_motion(int32_t dx, int32_t dy) {
    if (!dx && !dy) return;
    if (g_invert_mouse_x) dx = dx == INT32_MIN ? INT32_MAX : -dx;
    if (g_invert_mouse_y) dy = dy == INT32_MIN ? INT32_MAX : -dy;
    const uint64_t now = monotonic_ns();
    std::lock_guard lock(g_mouse_motion_mutex);
    if (trace_mouse_input()) {
        static unsigned seen = 0;
        if (seen < 12) {
            ++seen;
            log("mouse trace: movement %d,%d -> %s", dx, dy, now - g_camera_update < kCameraInputTimeout
                ? "direct camera" : mouse_gyro_on() ? "gyro" : "right stick");
        }
    }
    if (now - g_camera_update < kCameraInputTimeout) {
        if (now - g_camera_mouse_time >= kCameraInputTimeout) g_camera_mouse_x = g_camera_mouse_y = 0;
        g_camera_mouse_x += dx;
        g_camera_mouse_y += dy;
        g_camera_mouse_time = now;
        return;
    }
    if (mouse_gyro_on()) {
        g_mouse_motion.move(dx, dy, std::min(mouse_gyro_sens() * 3.0, 10.0), now);
    } else {
        g_mouse_dx.fetch_add(dx, std::memory_order_relaxed);
        g_mouse_dy.fetch_add(dy, std::memory_order_relaxed);
    }
}

static void flush_mouse_pointer(HWND window) {
    KillTimer(window, kMousePointerTimer);
    if (!g_mouse_pointer_timer) return;
    g_mouse_pointer_timer = false;
    int32_t dx = 0, dy = 0;
    if (g_mouse_pointer_fallback.take(dx, dy) &&
        g_mouse_capture.load() && GetForegroundWindow() == window) {
        static bool reported = false;
        if (!reported) {
            log("mouse: using window movement when relative input is unavailable");
            reported = true;
        }
        mouse_motion(dx, dy);
    }
}
bool read_mouse_gyro(unsigned sensor, MouseGyroSample& sample) {
    if(nx::display::settings().panel_open.load())return false;
    if(!g_window || GetForegroundWindow()!=g_window)return false; // PATCH-GYRO-STREAM-CONTINUITY
    if ((!mouse_gyro_on() || !g_mouse_capture.load()) && g_window && GetForegroundWindow()==g_window &&
        switch_pro_motion_selected()) return read_switch_pro_motion(sensor,&sample,1)>0; // PATCH-GYRO-STREAM-CONTINUITY
    if (!mouse_gyro_on()) return false;
    std::lock_guard lock(g_mouse_motion_mutex);
    sample=g_mouse_motion.sample(sensor,monotonic_ns());
    return true;
}

unsigned read_mouse_gyro_states(unsigned sensor,MouseGyroSample* samples,unsigned capacity) {
    if(nx::display::settings().panel_open.load())return 0;
    if(!g_window || GetForegroundWindow()!=g_window)return 0; // PATCH-GYRO-STREAM-CONTINUITY
    if ((!mouse_gyro_on() || !g_mouse_capture.load()) && g_window && GetForegroundWindow()==g_window &&
        switch_pro_motion_selected()) return read_switch_pro_motion(sensor,samples,capacity); // PATCH-GYRO-STREAM-CONTINUITY
    if (!mouse_gyro_on()) return 0;
    std::lock_guard lock(g_mouse_motion_mutex);
    return g_mouse_motion.samples(sensor,monotonic_ns(),samples,capacity);
}

// Re-centre the cursor so it cannot reach the screen edge and stop generating movement.
static void mouse_recenter(HWND w) {
    RECT r{};
    GetClientRect(w, &r);
    POINT c{(r.right - r.left) / 2, (r.bottom - r.top) / 2};
    ClientToScreen(w, &c);
    SetCursorPos(c.x, c.y);
    g_mouse_last = c;
    g_mouse_have_last = true;
}

static void mouse_set_capture(bool on) {
    if (on && !g_mouse_clip.update(g_window)) on = false;
    if (!on) g_mouse_clip.release();
    if (g_mouse_capture.exchange(on) == on) return;
    if (trace_mouse_input()) log("mouse trace: capture %s", on ? "on" : "off");
    g_mouse_pointer_fallback.reset();
    g_mouse_dx=0; g_mouse_dy=0;
    {
        std::lock_guard lock(g_mouse_motion_mutex);
        g_camera_update = g_camera_mouse_time = 0;
        g_camera_mouse_x = g_camera_mouse_y = 0;
        g_mouse_motion.capture(on,monotonic_ns());
    }
    if (on) {
        ShowCursor(FALSE);
        g_mouse_have_last = false;
        if (g_window) mouse_recenter(g_window);
    } else {
        ShowCursor(TRUE);
    }
}

static void mouse_refresh_capture() {
    const bool foreground=g_window&&GetForegroundWindow()==g_window;
    const bool panel=nx::display::settings().panel_open.load();
    mouse_set_capture(g_mouse_auto.wanted(mouse_on(),foreground,g_window&&IsIconic(g_window),panel));
    set_switch_pro_focus(g_mouse_auto.focused&&!g_mouse_auto.closing&&foreground&&!panel&&(!g_mouse_capture.load()||!mouse_gyro_on()));
}

#include "pc_settings_panel.inl"

bool headless() {  // NX_HEADLESS (platform.h)
    static const bool on = std::getenv("NX_HEADLESS") != nullptr;
    return on;
}

static bool key(int vk) {
    if (vk == VK_F1 || !g_window || GetForegroundWindow() != g_window) return false;
    const bool pressed = (GetAsyncKeyState(vk) & 0x8000) != 0;
    if (vk == VK_LBUTTON && g_ignore_menu_click.load()) {
        if (!pressed) g_ignore_menu_click.store(false);
        return false;
    }
    return pressed;
}

void read_pad(PadState& p) {
    if(nx::display::settings().panel_open.load()){p={};return;}
    const bool native_pro=read_switch_pro(p);
    if (native_pro && (!g_window || GetForegroundWindow()!=g_window)) p={};
    XINPUT_STATE xs{};
    if (!native_pro && XInputGetState(0, &xs) == ERROR_SUCCESS) {
        const auto& g = xs.Gamepad;
        if (g.wButtons & XINPUT_GAMEPAD_B) p.buttons |= kA;  // Nintendo layout
        if (g.wButtons & XINPUT_GAMEPAD_A) p.buttons |= kB;
        if (g.wButtons & XINPUT_GAMEPAD_Y) p.buttons |= kX;
        if (g.wButtons & XINPUT_GAMEPAD_X) p.buttons |= kY;
        if (g.wButtons & XINPUT_GAMEPAD_LEFT_SHOULDER) p.buttons |= kL;
        if (g.wButtons & XINPUT_GAMEPAD_RIGHT_SHOULDER) p.buttons |= kR;
        if (g.bLeftTrigger > 100) p.buttons |= kZL;
        if (g.bRightTrigger > 100) p.buttons |= kZR;
        if (g.wButtons & XINPUT_GAMEPAD_START) p.buttons |= kPlus;
        if (g.wButtons & XINPUT_GAMEPAD_BACK) p.buttons |= kMinus;
        if (g.wButtons & XINPUT_GAMEPAD_LEFT_THUMB) p.buttons |= kStickL;
        if (g.wButtons & XINPUT_GAMEPAD_RIGHT_THUMB) p.buttons |= kStickR;
        if (g.wButtons & XINPUT_GAMEPAD_DPAD_LEFT) p.buttons |= kLeft;
        if (g.wButtons & XINPUT_GAMEPAD_DPAD_UP) p.buttons |= kUp;
        if (g.wButtons & XINPUT_GAMEPAD_DPAD_RIGHT) p.buttons |= kRight;
        if (g.wButtons & XINPUT_GAMEPAD_DPAD_DOWN) p.buttons |= kDown;
        auto dz = [](int v) { return (v > -7849 && v < 7849) ? 0 : std::max(-kStickMax, std::min(kStickMax, v)); };
        p.lx = dz(g.sThumbLX);
        p.ly = dz(g.sThumbLY);
        p.rx = dz(g.sThumbRX);
        p.ry = dz(g.sThumbRY);
    }
    // PATCH-LAUNCHER-INPUTS: apply saved PC bindings without changing native controller input.
    const auto& bindings = pc_inputs();
    if (bindings.pressed(PcAction::Left, key)) p.lx = -kStickMax;
    if (bindings.pressed(PcAction::Right, key)) p.lx = kStickMax;
    if (bindings.pressed(PcAction::Up, key)) p.ly = kStickMax;
    if (bindings.pressed(PcAction::Down, key)) p.ly = -kStickMax;
    if (bindings.pressed(PcAction::A, key)) p.buttons |= kA;
    if (bindings.pressed(PcAction::B, key)) p.buttons |= kB;
    if (bindings.pressed(PcAction::X, key)) p.buttons |= kX;
    if (bindings.pressed(PcAction::Y, key)) p.buttons |= kY;
    if (bindings.pressed(PcAction::L, key)) p.buttons |= kL;
    if (bindings.pressed(PcAction::R, key)) p.buttons |= kR;
    if (bindings.pressed(PcAction::ZL, key)) p.buttons |= kZL;
    if (bindings.pressed(PcAction::ZR, key)) p.buttons |= kZR;
    if (bindings.pressed(PcAction::Plus, key)) p.buttons |= kPlus;
    if (bindings.pressed(PcAction::Minus, key)) p.buttons |= kMinus;
    if (bindings.pressed(PcAction::StickL, key)) p.buttons |= kStickL;
    if (bindings.pressed(PcAction::StickR, key)) p.buttons |= kStickR;
    if (bindings.pressed(PcAction::DpadLeft, key)) p.buttons |= kLeft;
    if (bindings.pressed(PcAction::DpadUp, key)) p.buttons |= kUp;
    if (bindings.pressed(PcAction::DpadRight, key)) p.buttons |= kRight;
    if (bindings.pressed(PcAction::DpadDown, key)) p.buttons |= kDown;
    // END PATCH-LAUNCHER-INPUTS
    // Mouse -> right stick: the accumulated movement since the last frame, as stick deflection. Clamped to the stick
    // range so a fast flick cannot wrap or overflow; there is no spring-back, so the camera keeps the position the
    // player left it at (which is how a mouse should behave).
    if (mouse_on() && !mouse_gyro_on() && g_mouse_capture.load(std::memory_order_relaxed)) {
        const int32_t dx = g_mouse_dx.exchange(0, std::memory_order_relaxed);
        const int32_t dy = g_mouse_dy.exchange(0, std::memory_order_relaxed);
        if (dx || dy) {
            // Keep slow mouse movement above the guest stick's inner dead zone.
            // Radial scaling preserves the direction of a diagonal input.
            const double length = std::hypot(double(dx), double(dy));
            const double gain = mouse_stick_sensitivity().load() * 384.0;
            const double radius = std::min(double(kStickMax), kStickMax * 0.18 + length * gain);
            p.rx = int32_t(dx / length * radius);
            p.ry = int32_t(-dy / length * radius);
            if (trace_mouse_input()) {
                static std::atomic<unsigned> seen{0};
                if (seen.load() < 12 && seen.fetch_add(1) < 12)
                    log("mouse trace: right stick sample %d,%d", p.rx, p.ry);
            }
        }
    }
    input_script(p);  // NX_INPUT_SCRIPT (input_script.cpp): unattended runs
}

static LRESULT CALLBACK wndproc(HWND h, UINT msg, WPARAM w, LPARAM l) {
    switch (msg) {
        case WM_CLOSE:
            g_mouse_auto.closing=true;mouse_refresh_capture();
            if (g_fps_window) ShowWindow(g_fps_window, SW_HIDE);
            nx::nvn::save_pipeline_cache_on_exit();
            log("window closed");
            ExitProcess(0);
        case WM_TIMER:
            if (w == kMousePointerTimer) {
                flush_mouse_pointer(h);
                return 0;
            }
            if (w == kFpsTimer) {
                if (!(GetAsyncKeyState(VK_LBUTTON) & 0x8000)) g_settings_click_blocked = false;
                mouse_refresh_capture();
                fps_overlay_tick();settings_panel_position(); return 0;
            }
            break;
        case WM_MOVE: case WM_SIZE: case WM_DPICHANGED:
            if (g_mouse_capture.load()) {
                if (!g_mouse_clip.update(h)) mouse_set_capture(false);
                else mouse_recenter(h);
            }
            fps_overlay_position();
            settings_panel_position();
            break;
        case WM_ENTERSIZEMOVE: case WM_ENTERMENULOOP:
            g_mouse_auto.suspend();mouse_refresh_capture();
            break;
        case WM_EXITSIZEMOVE: case WM_EXITMENULOOP:
            g_mouse_auto.resume();mouse_refresh_capture();
            break;
        case WM_DESTROY:
            g_mouse_auto.closing=true;mouse_refresh_capture();
            break;
        case WM_KEYDOWN:
            if (w == VK_F1 || (w == VK_F3 && (GetKeyState(VK_CONTROL) & 0x8000))) {
                if (!(l & (LPARAM(1) << 30))) settings_panel_toggle();
                return 0;
            }
            if(nx::display::settings().panel_open.load()){
                const int rows = kSettingsRows[g_settings_tab];
                if (w == VK_LEFT || w == VK_RIGHT) {
                    settings_panel_action(w == VK_LEFT ? -1 : 1);
                    return 0;
                }
                if(!(l&(LPARAM(1)<<30))){
                    if(w==VK_ESCAPE)settings_panel_close();
                    else if(w==VK_UP)g_settings_row=(g_settings_row+rows-1)%rows;
                    else if(w==VK_DOWN)g_settings_row=(g_settings_row+1)%rows;
                    else if(w==VK_TAB){g_settings_tab=1-g_settings_tab;g_settings_row=0;}
                    else if(w==VK_RETURN||w==VK_SPACE)settings_panel_action(1);
                    else if(w==VK_F11)toggle_fullscreen(h);
                    settings_panel_position();
                    InvalidateRect(g_settings_window,nullptr,FALSE);
                }
                return 0;
            }
            if ((w == VK_OEM_4 || w == VK_OEM_6) && !(l & (LPARAM(1) << 30)) &&
                g_mouse_capture.load() && mouse_gyro_on()) {
                auto& sensitivity=mouse_gyro_sens();
                sensitivity=std::clamp(sensitivity*(w == VK_OEM_4 ? 0.8 : 1.25),0.001,10.0);
                log("mouse gyro sensitivity: %.4f degrees/pixel",sensitivity);
                return 0;
            }
            if (w == VK_F3 && !(l & (LPARAM(1) << 30))) {
                g_fps_enabled = !g_fps_enabled;
                fps_overlay_tick();
                return 0;
            }
            if (w == VK_F11) toggle_fullscreen(h);
            break;
        case WM_SYSKEYDOWN:
            if (w == VK_RETURN) {  // Alt+Enter
                toggle_fullscreen(h);
                return 0;
            }
            break;
        case WM_SYSCHAR:
            if (w == VK_RETURN) return 0;  // no beep
            break;
        case WM_RBUTTONDOWN: case WM_RBUTTONUP:
            if(nx::display::settings().panel_open.load())return 0;
            break;
        case WM_LBUTTONUP:
            g_settings_click_blocked = false;
            g_ignore_menu_click.store(false);
            break;
        case WM_INPUT:
            if (trace_mouse_input()) {
                static unsigned seen = 0;
                if (seen < 8) {
                    ++seen;
                    log("mouse trace: raw event, captured=%d foreground=%d", int(g_mouse_capture.load()),
                        int(GetForegroundWindow() == h));
                }
            }
            if (g_mouse_capture.load() && GetForegroundWindow() == h) {
                RAWINPUT input{};
                UINT size = sizeof(input);
                const UINT bytes = GetRawInputData(reinterpret_cast<HRAWINPUT>(l), RID_INPUT, &input, &size,
                                                   sizeof(RAWINPUTHEADER));
                if (bytes != UINT(-1) && bytes >= sizeof(RAWINPUTHEADER) + sizeof(RAWMOUSE) &&
                    input.header.dwType == RIM_TYPEMOUSE && !(input.data.mouse.usFlags & MOUSE_MOVE_ABSOLUTE)) {
                    const auto& mouse = input.data.mouse;
                    if (mouse.lLastX || mouse.lLastY) {
                        g_mouse_pointer_fallback.relative(monotonic_ns());
                        mouse_motion(mouse.lLastX, mouse.lLastY);
                    }
                }
            }
            return DefWindowProcW(h, msg, w, l);
        case WM_MOUSEMOVE:
            if (trace_mouse_input()) {
                static unsigned seen = 0;
                if (seen < 8) {
                    ++seen;
                    log("mouse trace: pointer at %d,%d, captured=%d foreground=%d",
                        int(short(LOWORD(l))), int(short(HIWORD(l))), int(g_mouse_capture.load()),
                        int(GetForegroundWindow() == h));
                }
            }
            if (g_mouse_capture.load() && GetForegroundWindow() != h)
                mouse_refresh_capture();
            if (g_mouse_capture.load()) {
                POINT c{};
                GetCursorPos(&c);
                if (g_mouse_have_last) {
                    const LONG dx = c.x - g_mouse_last.x;
                    const LONG dy = c.y - g_mouse_last.y;
                    if (!g_raw_mouse) {
                        mouse_motion(dx, dy);
                    } else if (g_mouse_pointer_fallback.pointer(dx, dy, monotonic_ns()) && !g_mouse_pointer_timer) {
                        g_mouse_pointer_timer = true;
                        if (!SetTimer(h, kMousePointerTimer, USER_TIMER_MINIMUM, nullptr)) flush_mouse_pointer(h);
                    }
                    g_mouse_last = c;
                    // Re-centre once the cursor drifts away from the middle, so it never pins against a screen edge.
                    RECT r{};
                    GetClientRect(h, &r);
                    const int cx = (r.right - r.left) / 2, cy = (r.bottom - r.top) / 2;
                    POINT own = c;
                    ScreenToClient(h, &own);
                    if (std::abs(own.x - cx) > 100 || std::abs(own.y - cy) > 100) mouse_recenter(h);
                } else {
                    g_mouse_last = c;
                    g_mouse_have_last = true;
                }
            }
            break;
        case WM_KILLFOCUS:
            g_mouse_auto.focused=false;
            settings_panel_close();
            mouse_refresh_capture();
            break;
        case WM_SETFOCUS:
            g_mouse_auto.focused=true;mouse_refresh_capture();
            break;
        case WM_ACTIVATE:
            g_mouse_auto.focused=LOWORD(w)!=WA_INACTIVE;mouse_refresh_capture();
            fps_overlay_position();
            break;
    }
    return DefWindowProcW(h, msg, w, l);
}

// The window lives on its own thread so its message loop keeps running whatever the game threads do.
static void window_thread(std::atomic<bool>* ready) {
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    WNDCLASSW wc{};
    wc.lpfnWndProc = wndproc;
    wc.hInstance = GetModuleHandleW(nullptr);
    const std::wstring cls = widen(nx::game::kInfo.title) + L"Recomp";  // tools/capture.ps1 finds the window by it
    wc.lpszClassName = cls.c_str();
    wc.hCursor = LoadCursor(nullptr, IDC_ARROW);
    RegisterClassW(&wc);
    // The render resolution's aspect (NX_RESOLUTION, default 16:9), about 80% of the screen height, centred.
    unsigned rw = 16, rh = 9;
    if (const char* r = std::getenv("NX_RESOLUTION")) std::sscanf(r, "%ux%u", &rw, &rh);
    int sh = GetSystemMetrics(SM_CYSCREEN);
    int ch = std::max(540, sh * 8 / 10), cw = int(int64_t(ch) * rw / std::max(1u, rh));
    const int max_width = GetSystemMetrics(SM_CXSCREEN) * 9 / 10;
    if (cw > max_width) { cw = max_width; ch = int(int64_t(cw) * rh / std::max(1u, rw)); }
    RECT r{0, 0, cw, ch};
    AdjustWindowRect(&r, WS_OVERLAPPEDWINDOW, FALSE);
    int w = r.right - r.left, h = r.bottom - r.top;
    int x = (GetSystemMetrics(SM_CXSCREEN) - w) / 2, y = (sh - h) / 2;
    // NX_HEADLESS: created hidden (the surface still needs a window), never brought to the front.
    const DWORD style = headless() ? (kWindowed & ~WS_VISIBLE) : kWindowed;
    g_window = CreateWindowW(wc.lpszClassName, (widen(nx::game::kInfo.title) + L" (Switch recomp)  -  F1: settings").c_str(), style,
                             std::max(0, x), std::max(0, y), w, h, nullptr, nullptr, wc.hInstance, nullptr);
    if (!headless()) {
        const RAWINPUTDEVICE mouse{1, 2, 0, g_window};
        g_raw_mouse = RegisterRawInputDevices(&mouse, 1, sizeof(mouse)) != FALSE;
        if (!g_raw_mouse) log("mouse: raw input unavailable; using pointer movement");
        const char* overlay = std::getenv("NX_FPS_OVERLAY");
        g_fps_enabled = !(overlay && overlay[0] == '0');
        const char* fullscreen = std::getenv("NX_FULLSCREEN");
        if (settings_load(fullscreen && fullscreen[0] == '1')) toggle_fullscreen(g_window);
    }
    if (!headless()) SetForegroundWindow(g_window);
    fps_overlay_create(g_window);
    start_switch_pro();
    g_mouse_auto.focused=GetForegroundWindow()==g_window;
    mouse_refresh_capture();
    *ready = true;
    MSG m;
    while (GetMessageW(&m, nullptr, 0, 0) > 0) {
        TranslateMessage(&m);
        DispatchMessageW(&m);
    }
}

void* create_window() {
    if (!g_window) {
        static std::atomic<bool> ready{false};
        std::thread(window_thread, &ready).detach();
        while (!ready) Sleep(1);
    }
    return g_window;
}

bool window_minimized() { return g_window && IsIconic(g_window); }

void window_size(uint32_t& w, uint32_t& h) {
    RECT r{};
    if (g_window) GetClientRect(g_window, &r);
    w = uint32_t(r.right - r.left);
    h = uint32_t(r.bottom - r.top);
}

void screen_size(uint32_t& w, uint32_t& h) { window_size(w, h); }

// ---- input: XInput pad 0 + keyboard ---------------------------------------------------------------------------


// ---- audio: XAudio2 -------------------------------------------------------------------------------------------

namespace {

std::atomic<uint32_t> g_queued{0};
AudioDone g_done = nullptr;

struct Voice : IXAudio2VoiceCallback {
    void STDMETHODCALLTYPE OnBufferEnd(void* ctx) noexcept override {
        auto* p = static_cast<std::pair<void*, std::vector<uint8_t>>*>(ctx);
        g_queued--;
        g_done(p->first);
        delete p;
    }
    void STDMETHODCALLTYPE OnVoiceProcessingPassStart(UINT32) noexcept override {}
    void STDMETHODCALLTYPE OnVoiceProcessingPassEnd() noexcept override {}
    void STDMETHODCALLTYPE OnStreamEnd() noexcept override {}
    void STDMETHODCALLTYPE OnBufferStart(void*) noexcept override {}
    void STDMETHODCALLTYPE OnLoopEnd(void*) noexcept override {}
    void STDMETHODCALLTYPE OnVoiceError(void*, HRESULT result) noexcept override { log("audio: XAudio2 voice error: 0x%08x", unsigned(result)); } // PATCH-SP2-AUDIO-OUTPUT
};

IXAudio2* g_xa = nullptr;
IXAudio2SourceVoice* g_voice = nullptr;
Voice g_callback;

}  // namespace

bool audio_open(AudioDone done) {
    g_done = done;
    // Headless test runs (and NX_MUTE=1) are silent: no device, the callers pace themselves with a timer.
    if (headless() || std::getenv("NX_MUTE")) return false;
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    HRESULT result=XAudio2Create(&g_xa, 0, XAUDIO2_DEFAULT_PROCESSOR);
    if (FAILED(result)) { log("audio: XAudio2Create failed: 0x%08x", unsigned(result)); return false; }
    IXAudio2MasteringVoice* master = nullptr;
    result=g_xa->CreateMasteringVoice(&master);
    if (FAILED(result)) { log("audio: CreateMasteringVoice failed: 0x%08x", unsigned(result)); g_xa->Release(); g_xa=nullptr; return false; }
    WAVEFORMATEX wf{};
    wf.wFormatTag = WAVE_FORMAT_PCM;
    wf.nChannels = 2;
    wf.nSamplesPerSec = 48000;
    wf.wBitsPerSample = 16;
    wf.nBlockAlign = 4;
    wf.nAvgBytesPerSec = 48000 * 4;
    result=g_xa->CreateSourceVoice(&g_voice, &wf, 0, 2.0f, &g_callback);
    if (SUCCEEDED(result)) result=g_voice->Start();
    if (FAILED(result)) {
        log("audio: XAudio2 source setup failed: 0x%08x", unsigned(result));
        if(g_voice)g_voice->DestroyVoice(); g_voice=nullptr; master->DestroyVoice(); g_xa->Release(); g_xa=nullptr; return false;
    }
    log("audio: XAudio2 output ready (48000 Hz, stereo PCM16)");
    return true;
}

bool audio_submit(const void* data, size_t bytes, void* ctx) {
    if (!g_voice || !data || !bytes || bytes%4 || bytes>XAUDIO2_MAX_BUFFER_BYTES) return false; // PATCH-SP2-AUDIO-OUTPUT
    auto* p = new std::pair<void*, std::vector<uint8_t>>(
        ctx, std::vector<uint8_t>(static_cast<const uint8_t*>(data), static_cast<const uint8_t*>(data) + bytes));
    XAUDIO2_BUFFER xb{};
    xb.AudioBytes = UINT32(bytes);
    xb.pAudioData = p->second.data();
    xb.pContext = p;
    g_queued++;
    HRESULT result=g_voice->SubmitSourceBuffer(&xb);
    if(FAILED(result)) {
        g_queued--; delete p;
        log("audio: SubmitSourceBuffer failed: 0x%08x", unsigned(result));
        return false;
    }
    return true;
}

uint32_t audio_queued() { return g_queued; }

// ---- Vulkan ---------------------------------------------------------------------------------------------------

void* vulkan_get_instance_proc_addr() {
    HMODULE m = LoadLibraryW(L"vulkan-1.dll");
    return m ? reinterpret_cast<void*>(GetProcAddress(m, "vkGetInstanceProcAddr")) : nullptr;
}

const char* vulkan_surface_extension() { return VK_KHR_WIN32_SURFACE_EXTENSION_NAME; }

int vulkan_create_surface(void* instance, void* native_window, uint64_t* surface, void* gipa) {
    auto create = reinterpret_cast<PFN_vkCreateWin32SurfaceKHR>(
        reinterpret_cast<PFN_vkGetInstanceProcAddr>(gipa)(static_cast<VkInstance>(instance), "vkCreateWin32SurfaceKHR"));
    VkWin32SurfaceCreateInfoKHR ci{VK_STRUCTURE_TYPE_WIN32_SURFACE_CREATE_INFO_KHR};
    ci.hinstance = GetModuleHandleW(nullptr);
    ci.hwnd = static_cast<HWND>(native_window);
    VkSurfaceKHR s = VK_NULL_HANDLE;
    VkResult r = create(static_cast<VkInstance>(instance), &ci, nullptr, &s);
    *surface = reinterpret_cast<uint64_t>(s);
    return r;
}

}  // namespace nx::plat

// ---- crash handler, watchpoints, entry --------------------------------------------------------------------------

namespace {

// NX_WATCH=<hex address>: hardware write watchpoint (DR0, 8 bytes) on the main thread; each write (up to 30) logs
// the host module/offset and the guest context.
uint64_t g_watch = 0;

void arm_watch(HANDLE thread) {
    CONTEXT ctx{};
    ctx.ContextFlags = CONTEXT_DEBUG_REGISTERS;
    GetThreadContext(thread, &ctx);
    ctx.Dr0 = g_watch;
    ctx.Dr7 = (1ull << 0) | (1ull << 16) | (3ull << 18);  // L0, R/W0 = write, LEN0 = 8 bytes
    SetThreadContext(thread, &ctx);
}

void dump_guest(nx::CPU& c) {
    using namespace nx;
    log("  guest lr %s  sp %llx  tpidr %llx  tpidrro %llx", describe(c.x[30]).c_str(), (unsigned long long)c.x[31],
        (unsigned long long)c.tpidr, (unsigned long long)c.tpidrro);
    for (int k = 0; k < 32; k += 4)
        log("  x%-2d %016llx %016llx %016llx %016llx", k, (unsigned long long)c.x[k], (unsigned long long)c.x[k + 1],
            (unsigned long long)c.x[k + 2], (unsigned long long)c.x[k + 3]);
    backtrace(c);
}

uint64_t exe_va(void* p) { return uint64_t(p) - uint64_t(GetModuleHandleW(nullptr)) + 0x140000000ull; }

LONG WINAPI watch_handler(EXCEPTION_POINTERS* e) {
    if (e->ExceptionRecord->ExceptionCode != EXCEPTION_SINGLE_STEP || !g_watch) return EXCEPTION_CONTINUE_SEARCH;
    nx::log("WATCH: %llx written (now %llx) at %s.exe+%llx (tools/symbolize.py)", (unsigned long long)g_watch,
            (unsigned long long)nx::ld<uint64_t>(g_watch), nx::game::kInfo.id, (unsigned long long)exe_va(e->ExceptionRecord->ExceptionAddress));
    dump_guest(nx::current_cpu());
    static int hits = 0;
    if (++hits >= 30) e->ContextRecord->Dr7 = 0;
    return EXCEPTION_CONTINUE_EXECUTION;
}

// "<module>+<offset>" for a host code address; our own exe as the linker's VA (tools/symbolize.py reads the map).
std::string host_where(uint64_t pc) {
    HMODULE m = nullptr;
    if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                            reinterpret_cast<LPCWSTR>(pc), &m))
        return "?";
    char b[MAX_PATH + 32];
    if (m == GetModuleHandleW(nullptr)) {
        std::snprintf(b, sizeof b, "%s.exe+%llx", nx::game::kInfo.id, (unsigned long long)exe_va(reinterpret_cast<void*>(pc)));
        return b;
    }
    char path[MAX_PATH] = "?";
    GetModuleFileNameA(m, path, MAX_PATH);
    const char* name = std::max(std::strrchr(path, '\\'), std::strrchr(path, '/'));
    std::snprintf(b, sizeof b, "%s+%llx", name ? name + 1 : path, (unsigned long long)(pc - uint64_t(m)));
    return b;
}

// The host call stack at the fault, unwound from its context with the x64 unwind tables.
void host_backtrace(const CONTEXT& at) {
    CONTEXT c = at;
    for (int k = 0; k < 16 && c.Rip; k++) {
        nx::log("  host #%-2d %s", k, host_where(c.Rip).c_str());
        DWORD64 base = 0;
        PRUNTIME_FUNCTION f = RtlLookupFunctionEntry(c.Rip, &base, nullptr);
        if (!f) {  // a leaf function: the return address is at rsp
            c.Rip = *reinterpret_cast<DWORD64*>(c.Rsp);
            c.Rsp += 8;
            continue;
        }
        void* handler_data = nullptr;
        DWORD64 frame = 0;
        RtlVirtualUnwind(UNW_FLAG_NHANDLER, base, c.Rip, f, &c, &handler_data, &frame, nullptr);
    }
}

LONG WINAPI crash_handler(EXCEPTION_POINTERS* e) {
    auto* r = e->ExceptionRecord;
    uint64_t info = r->NumberParameters > 1 ? r->ExceptionInformation[1] : 0;
    nx::log("CRASH: exception %08lx at %s (tools/symbolize.py for the exe), data address %llx", r->ExceptionCode,
            host_where(uint64_t(r->ExceptionAddress)).c_str(), (unsigned long long)info);
    {
        const CONTEXT& g = *e->ContextRecord;
        nx::log("  host regs rip %llx rsp %llx rbp %llx", (unsigned long long)g.Rip, (unsigned long long)g.Rsp,
                (unsigned long long)g.Rbp);
        nx::log("  host regs rax %llx rbx %llx rcx %llx rdx %llx", (unsigned long long)g.Rax,
                (unsigned long long)g.Rbx, (unsigned long long)g.Rcx, (unsigned long long)g.Rdx);
        nx::log("  host regs rsi %llx rdi %llx r8 %llx r9 %llx", (unsigned long long)g.Rsi,
                (unsigned long long)g.Rdi, (unsigned long long)g.R8, (unsigned long long)g.R9);
        nx::log("  host regs r10 %llx r11 %llx r12 %llx r13 %llx r14 %llx r15 %llx",
                (unsigned long long)g.R10, (unsigned long long)g.R11, (unsigned long long)g.R12,
                (unsigned long long)g.R13, (unsigned long long)g.R14, (unsigned long long)g.R15);
    }
    if (r->ExceptionCode == EXCEPTION_ACCESS_VIOLATION)
        nx::capture_mesh_failure(nx::current_cpu(), info);
    host_backtrace(*e->ContextRecord);
    dump_guest(nx::current_cpu());
    return EXCEPTION_EXECUTE_HANDLER;
}

}  // namespace

// NX_THROW_TRACE=1: log the host call stack of every C++ throw that is not a guest longjmp (first chance).
LONG WINAPI throw_tracer(EXCEPTION_POINTERS* e) {
    if (e->ExceptionRecord->ExceptionCode != 0xE06D7363) return EXCEPTION_CONTINUE_SEARCH;
    void* frames[24];
    USHORT n = RtlCaptureStackBackTrace(0, 24, frames, nullptr);
    std::string s = "C++ throw, host stack:";
    for (USHORT k = 0; k < n; k++) {
        char b[32];
        std::snprintf(b, sizeof b, " %llx", (unsigned long long)exe_va(frames[k]));
        s += b;
    }
    nx::log("%s", s.c_str());
    return EXCEPTION_CONTINUE_SEARCH;
}

int main(int argc, char** argv) {
    if(const char* aes=std::getenv("NX_HOST_AES");aes&&aes[0]=='1')nx::log("host AES-128: %s (CPUID checked; scalar fallback retained)",nx::host_aes128_enabled()?"hardware enabled":"hardware unavailable/disabled");
    nx::plat::start_memory_guard();  // before anything can grow: a leak must never freeze the machine (memguard_win.cpp)
    {
        // PATCH-TIMER-RESOLUTION: prove the period the sleeps are rounded to (15 or 16 = the 15.6 ms default, 1 = asked
        // for). A host build that calls sleep_for() in the frame loop at 15.6 ms cannot run a 60 Hz game.
        auto period = [] {
            DWORD now = timeGetTime();
            while (timeGetTime() == now) {
            }
            DWORD a = timeGetTime();
            Sleep(1);
            return timeGetTime() - a;
        }();
        nx::log("host: timer period %lu ms", (unsigned long)period);
    }
    SetUnhandledExceptionFilter(crash_handler);
    if (const char* t = std::getenv("NX_THROW_TRACE"); t && *t == '1') AddVectoredExceptionHandler(1, throw_tracer);
    if (const char* w = std::getenv("NX_WATCH")) {
        g_watch = std::strtoull(w, nullptr, 16);
        AddVectoredExceptionHandler(1, watch_handler);
        arm_watch(GetCurrentThread());
        nx::log("watching writes to %llx", (unsigned long long)g_watch);
    }
    try {
        if (argc == 2 && !std::strcmp(argv[1], "--compile-shaders-only"))
            return int(nx::nvn::prepare_shader_warmup());
        if(argc==2&&!std::strcmp(argv[1],"--prepare-known-pipelines")){
            _putenv_s("NX_PIPELINE_PREPARE_ONLY","1");_putenv_s("NX_HEADLESS","1");
            _putenv_s("NX_PIPE_CAP","128");_putenv_s("NX_SHADER_MODULE_CAP","32");
            return nx::nvn::prepare_known_pipelines_ui();
        }
#ifdef NX_PIPELINE_PREPARATION_FIXTURE
        if(argc==2&&!std::strcmp(argv[1],"--parallel-upload-fixture")){
            _putenv_s("NX_HEADLESS","1");return nx::nvn::parallel_upload_fixture();
        }
        if(argc==2&&!std::strcmp(argv[1],"--compact-uniform-fixture")){
            _putenv_s("NX_HEADLESS","1");return nx::nvn::compact_uniform_fixture();
        }
        if(argc==2&&!std::strcmp(argv[1],"--buffer-range-fixture")){
            _putenv_s("NX_HEADLESS","1");return nx::nvn::buffer_range_fixture();
        }
        if(argc==2&&!std::strcmp(argv[1],"--sync-chunk-fixture")){
            _putenv_s("NX_PIPELINE_PREPARE_ONLY","1");_putenv_s("NX_HEADLESS","1");return nx::nvn::sync_chunk_fixture();
        }
        if(argc==2&&!std::strcmp(argv[1],"--host-aes-wrapper-fixture"))return nx::nvn::host_aes_wrapper_fixture();
        if(argc==2&&!std::strcmp(argv[1],"--resource-reuse-fixture")){
            _putenv_s("NX_PIPELINE_PREPARE_ONLY","1");_putenv_s("NX_HEADLESS","1");return nx::nvn::resource_reuse_fixture();
        }
        if(argc==2&&!std::strcmp(argv[1],"--resource-profile-fixture"))return nx::nvn::resource_profile_fixture();
        if(argc==2&&(!std::strcmp(argv[1],"--cancel-first-pipeline-fixture")||!std::strcmp(argv[1],"--cancel-last-pipeline-fixture"))){
            _putenv_s("NX_PIPELINE_PREPARE_ONLY","1");_putenv_s("NX_HEADLESS","1");
            std::atomic<bool> cancel=false;const uint32_t after=std::strstr(argv[1],"first")?1:2;
            return nx::nvn::prepare_known_pipelines(cancel,[&](auto p){if(p.done>=after)cancel=true;});
        }
        if(argc==2&&!std::strcmp(argv[1],"--cancel-pipeline-fixture")){
            std::atomic<bool> cancel=true;
            return nx::nvn::prepare_known_pipelines(cancel,[](auto){});
        }
        if(argc==2&&!std::strcmp(argv[1],"--record-pipeline-fixture")){
            _putenv_s("NX_PIPELINE_PREPARE_ONLY","1");_putenv_s("NX_HEADLESS","1");_putenv_s("NX_PIPELINE_RECIPES","1");
            return nx::nvn::record_pipeline_fixture();
        }
#endif
        if (argc != 1) {
            nx::log("usage: sp2-v552.exe [--compile-shaders-only | --prepare-known-pipelines]");
            return 1;
        }
        nx::boot();
    } catch (const nx::LongJmp& j) {
        nx::fatal("longjmp to buffer %llx with no setjmp frame", (unsigned long long)j.buf);
    } catch (const std::exception& e) {
        nx::fatal("host exception: %s", e.what());
    }
    return 0;
}
