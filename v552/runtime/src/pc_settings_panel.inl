// Included by platform_win.cpp. Everything related to the panel window runs
// on the game's window thread. The runtime settings it publishes are atomic.
static HWND g_settings_window = nullptr;
static bool g_settings_click_blocked = false;
static std::atomic<bool> g_ignore_menu_click{false};
static int g_settings_tab = 0;
static int g_settings_row = 0;
static bool g_settings_save_failed = false;
static bool g_sensitivity_drag = false;

static std::filesystem::path settings_path() {
    const char* portable = std::getenv("RECOMPLAUNCHER_DATA");
    return std::filesystem::u8path(portable && *portable ? portable : data_root()) / "pc-settings.ini";
}

static bool settings_load(bool fullscreen) {
    FILE* file = _wfopen(settings_path().c_str(), L"r");
    if (!file) return fullscreen;
    int mouse, invert_y, fsr, sharpen, overlay, full;
    int invert_x = 0;
    double gyro, stick;
    const int fields = std::fscanf(file, "[PC settings v1]\nMouseAim=%d\nInvertY=%d\nGyroSensitivity=%lf\n"
        "MouseSensitivity=%lf\nFSR=%d\nSharpening=%d\nPerformanceOverlay=%d\nFullscreen=%d\nInvertX=%d",
        &mouse, &invert_y, &gyro, &stick, &fsr, &sharpen, &overlay, &full, &invert_x);
    std::fclose(file);
    if (fields < 8 || !std::isfinite(gyro) || gyro < 0.001 || gyro > 10 ||
        !std::isfinite(stick) || stick <= 0 || stick > 10 || sharpen < 0 || sharpen > 200) return fullscreen;
    mouse_enabled().store(mouse != 0);
    g_invert_mouse_y = invert_y != 0;
    g_invert_mouse_x = invert_x != 0;
    mouse_gyro_sens() = gyro;
    mouse_stick_sensitivity().store(stick);
    nx::display::settings().fsr.store(fsr != 0);
    nx::display::settings().sharpness.store(unsigned(sharpen));
    g_fps_enabled = overlay != 0;
    return full != 0;
}

static void settings_save() {
    const auto path = settings_path();
    auto temporary = path;
    temporary += L"." + std::to_wstring(GetCurrentProcessId()) + L".tmp";
    FILE* file = _wfopen(temporary.c_str(), L"w");
    bool saved = false;
    if (file) {
        auto& display = nx::display::settings();
        const bool written = std::fprintf(file, "[PC settings v1]\nMouseAim=%d\nInvertY=%d\nGyroSensitivity=%.8g\n"
            "MouseSensitivity=%.8g\nFSR=%d\nSharpening=%u\nPerformanceOverlay=%d\nFullscreen=%d\nInvertX=%d\n",
            int(mouse_on()), int(g_invert_mouse_y), mouse_gyro_sens(), mouse_stick_sensitivity().load(),
            int(display.fsr.load()), display.sharpness.load(), int(g_fps_enabled), int(g_fullscreen),
            int(g_invert_mouse_x)) > 0;
        const bool closed = std::fclose(file) == 0;
        saved = written && closed && MoveFileExW(temporary.c_str(), path.c_str(),
                                                MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH);
        if (!saved) DeleteFileW(temporary.c_str());
    }
    g_settings_save_failed = !saved;
    if (!saved) log("PC settings: could not save");
}

static constexpr int kPanelWidth = 590;
static constexpr int kPanelHeight = 366;
static constexpr int kFirstRow = 133;
static constexpr int kRowHeight = 44;
static constexpr int kSettingsRows[] = {4, 4};
static constexpr int kSliderStart = 330;
static constexpr int kSliderEnd = 499;
static constexpr int kSensitivityMin = 25;
static constexpr int kSensitivityMax = 500;
static constexpr int kSensitivityStep = 5;

static int sensitivity_percent() {
    return int(std::lround(100 * mouse_stick_sensitivity().load()));
}

static void set_sensitivity_percent(int percent) {
    const double next = std::clamp(percent, kSensitivityMin, kSensitivityMax) / 100.0;
    const double previous = mouse_stick_sensitivity().exchange(next);
    mouse_gyro_sens() = std::clamp(mouse_gyro_sens() * (next / previous), 0.001, 10.0);
}

static void sensitivity_from_pointer(int x) {
    constexpr int steps = (kSensitivityMax - kSensitivityMin) / kSensitivityStep;
    const int step = MulDiv(std::clamp(x, kSliderStart, kSliderEnd) - kSliderStart, steps, kSliderEnd - kSliderStart);
    set_sensitivity_percent(kSensitivityMin + step * kSensitivityStep);
    InvalidateRect(g_settings_window, nullptr, FALSE);
}

static void finish_sensitivity_drag() {
    if (!g_sensitivity_drag) return;
    g_sensitivity_drag = false;
    if (GetCapture() == g_settings_window) ReleaseCapture();
    settings_save();
}

static void settings_panel_position() {
    if (!g_settings_window) return;
    if (!nx::display::settings().panel_open.load() || IsIconic(g_window) || GetForegroundWindow() != g_window) {
        ShowWindow(g_settings_window, SW_HIDE);
        return;
    }
    RECT client{};
    GetClientRect(g_window, &client);
    const int dpi = int(GetDpiForWindow(g_window));
    const int width = std::max(1, std::min({int(client.right),
        MulDiv(client.bottom, kPanelWidth, kPanelHeight), MulDiv(kPanelWidth, dpi, 96)}));
    const int height = std::max(1, MulDiv(width, kPanelHeight, kPanelWidth));
    POINT origin{(client.right - width) / 2, (client.bottom - height) / 2};
    ClientToScreen(g_window, &origin);
    SetWindowPos(g_settings_window, HWND_TOP, origin.x, origin.y, width, height, SWP_NOACTIVATE | SWP_SHOWWINDOW);
}

static void settings_panel_close() {
    auto& panel_open = nx::display::settings().panel_open;
    if (!panel_open.load()) return;
    finish_sensitivity_drag();
    if (GetAsyncKeyState(VK_LBUTTON) & 0x8000) g_ignore_menu_click.store(true);
    panel_open.store(false);
    if (g_settings_window) ShowWindow(g_settings_window, SW_HIDE);
    mouse_refresh_capture();
}

static void settings_panel_action(int direction) {
    if (g_settings_tab == 0) {
        switch (g_settings_row) {
            case 0: mouse_enabled().store(!mouse_on()); break;
            case 1: set_sensitivity_percent(sensitivity_percent() + direction * kSensitivityStep); break;
            case 2: g_invert_mouse_y = !g_invert_mouse_y; break;
            case 3: g_invert_mouse_x = !g_invert_mouse_x; break;
        }
    } else {
        auto& display = nx::display::settings();
        switch (g_settings_row) {
            case 0: display.fsr.store(!display.fsr.load()); break;
            case 1: display.adjust_sharpness(direction); break;
            case 2: g_fps_enabled = !g_fps_enabled; fps_overlay_tick(); break;
            case 3: toggle_fullscreen(g_window); break;
        }
    }
    settings_save();
    settings_panel_position();
    InvalidateRect(g_settings_window, nullptr, FALSE);
}

static const wchar_t* setting_value(int row, wchar_t* number, size_t length) {
    const auto on_off = [](bool on) { return on ? L"On" : L"Off"; };
    if (g_settings_tab == 0) {
        switch (row) {
            case 0: return on_off(mouse_on());
            case 1:
                std::swprintf(number, length, L"%d%%", sensitivity_percent());
                return number;
            case 2: return on_off(g_invert_mouse_y);
            case 3: return on_off(g_invert_mouse_x);
        }
    } else {
        switch (row) {
            case 0: return on_off(nx::display::settings().fsr.load());
            case 1:
                std::swprintf(number, length, L"%.1f", nx::display::settings().sharpness.load() / 100.0);
                return number;
            case 2: return on_off(g_fps_enabled);
            case 3: return on_off(g_fullscreen);
        }
    }
    return L"";
}

static void settings_panel_paint(HWND window) {
    PAINTSTRUCT paint{};
    HDC dc = BeginPaint(window, &paint);
    RECT client{};
    GetClientRect(window, &client);
    auto scale = [&](int value) { return MulDiv(value, client.right, kPanelWidth); };
    auto pixel_rect = [&](int left, int top, int right, int bottom) -> RECT {
        return {scale(left), scale(top), scale(right), scale(bottom)};
    };
    auto box = [&](int left, int top, int right, int bottom, COLORREF color) {
        RECT rect = pixel_rect(left, top, right, bottom);
        HBRUSH brush = CreateSolidBrush(color);
        FillRect(dc, &rect, brush);
        DeleteObject(brush);
    };
    auto font = [&](int size, int weight) {
        return CreateFontW(-std::max(1, scale(size)), 0, 0, 0, weight, FALSE, FALSE, FALSE,
            DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS, CLEARTYPE_QUALITY, DEFAULT_PITCH, L"Segoe UI");
    };
    const HFONT body = font(17, FW_NORMAL);
    const HFONT title = font(28, FW_SEMIBOLD);
    const HGDIOBJ previous = SelectObject(dc, title);
    SetBkMode(dc, TRANSPARENT);
    auto text = [&](const wchar_t* value, int left, int top, int right, int bottom,
                    COLORREF color, UINT align = DT_LEFT) {
        RECT rect = pixel_rect(left, top, right, bottom);
        SetTextColor(dc, color);
        DrawTextW(dc, value, -1, &rect, align | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX | DT_END_ELLIPSIS);
    };
    constexpr COLORREF white = RGB(240, 244, 253), muted = RGB(171, 183, 203);
    constexpr COLORREF accent = RGB(177, 242, 119), selected = RGB(46, 64, 79), tile = RGB(30, 40, 54);
    box(0, 0, kPanelWidth, kPanelHeight, RGB(17, 23, 33));
    box(0, 0, kPanelWidth, 4, accent);
    text(L"Settings", 24, 16, 440, 68, white);
    SelectObject(dc, body);
    box(494, 24, 566, 59, tile);
    text(L"Close", 494, 24, 566, 59, white, DT_CENTER);
    for (int tab = 0; tab < 2; ++tab) {
        const int x = 24 + tab * 139;
        box(x, 78, x + 131, 114, g_settings_tab == tab ? selected : tile);
        text(tab == 0 ? L"Mouse" : L"Display", x, 78, x + 131, 114,
             g_settings_tab == tab ? accent : white, DT_CENTER);
    }
    static constexpr const wchar_t* labels[][4] = {
        {L"Mouse aiming", L"Sensitivity", L"Invert vertical aim", L"Invert horizontal aim"},
        {L"Fullscreen upscaling (FSR 1)", L"FSR sharpening stops", L"FPS and memory display", L"Fullscreen"}
    };
    for (int row = 0; row < kSettingsRows[g_settings_tab]; ++row) {
        const int y = kFirstRow + row * kRowHeight;
        const bool slider = g_settings_tab == 0 && row == 1;
        box(24, y, 566, y + 38, row == g_settings_row ? selected : tile);
        wchar_t number[32]{};
        text(labels[g_settings_tab][row], 38, y, 378, y + 38, white);
        const auto* value = setting_value(row, number, std::size(number));
        if (slider) {
            const int handle = kSliderStart + MulDiv(std::clamp(sensitivity_percent(), kSensitivityMin, kSensitivityMax)
                - kSensitivityMin, kSliderEnd - kSliderStart, kSensitivityMax - kSensitivityMin);
            box(kSliderStart, y + 17, kSliderEnd, y + 21, muted);
            box(kSliderStart, y + 17, handle, y + 21, accent);
            box(handle - 5, y + 11, handle + 5, y + 27, accent);
            text(value, 508, y, 557, y + 38, accent, DT_RIGHT);
        } else {
            text(value, 432, y, 510, y + 38, accent, DT_CENTER);
        }
        if (g_settings_tab == 1 && row == 1) {
            text(L"−", 388, y, 432, y + 38, white, DT_CENTER);
            text(L"+", 510, y, 554, y + 38, white, DT_CENTER);
        }
    }
    text(g_settings_save_failed ? L"Could not save settings. Changes apply for this session."
         : L"F1 / Esc to close", 24, 320, 566, 352, muted);
    SelectObject(dc, previous);
    DeleteObject(body);
    DeleteObject(title);
    EndPaint(window, &paint);
}

static LRESULT CALLBACK settings_panel_proc(HWND window, UINT msg, WPARAM w, LPARAM l) {
    switch (msg) {
        case WM_MOUSEACTIVATE: return MA_NOACTIVATE;
        case WM_ERASEBKGND: return 1;
        case WM_LBUTTONDOWN:
            if (!g_settings_click_blocked) {
                RECT client{};
                GetClientRect(window, &client);
                const int x = MulDiv(short(LOWORD(l)), kPanelWidth, client.right);
                const int y = MulDiv(short(HIWORD(l)), kPanelHeight, client.bottom);
                if (x >= 494 && x < 566 && y >= 24 && y < 59) {
                    settings_panel_close();
                } else if (x >= 24 && x < 294 && y >= 78 && y < 114) {
                    g_settings_tab = x >= 163 ? 1 : 0;
                    g_settings_row = 0;
                    InvalidateRect(window, nullptr, FALSE);
                } else if (x >= 24 && x < 566 && y >= kFirstRow) {
                    const int row = (y - kFirstRow) / kRowHeight;
                    if (row < kSettingsRows[g_settings_tab] && (y - kFirstRow) % kRowHeight < 38) {
                        g_settings_row = row;
                        if (g_settings_tab == 0 && row == 1) {
                            if (x >= kSliderStart - 8 && x <= kSliderEnd + 8) {
                                g_sensitivity_drag = true;
                                SetCapture(window);
                                sensitivity_from_pointer(x);
                            }
                        } else if (row != 1 || (x >= 388 && x < 432) || (x >= 510 && x < 554)) {
                            settings_panel_action(x < 432 && row == 1 ? -1 : 1);
                        }
                        InvalidateRect(window, nullptr, FALSE);
                    }
                }
            }
            return 0;
        case WM_MOUSEMOVE:
            if (g_sensitivity_drag) {
                RECT client{};
                GetClientRect(window, &client);
                sensitivity_from_pointer(MulDiv(short(LOWORD(l)), kPanelWidth, client.right));
            }
            return 0;
        case WM_LBUTTONUP:
            g_settings_click_blocked = false;
            finish_sensitivity_drag();
            return 0;
        case WM_CAPTURECHANGED:
            finish_sensitivity_drag();
            return 0;
        case WM_PAINT:
            settings_panel_paint(window);
            return 0;
    }
    return DefWindowProcW(window, msg, w, l);
}

static void settings_panel_toggle() {
    auto& state = nx::display::settings();
    if (state.panel_open.load()) {
        settings_panel_close();
        return;
    }
    if (!g_settings_window) {
        WNDCLASSW wc{};
        wc.lpfnWndProc = settings_panel_proc;
        wc.hInstance = GetModuleHandleW(nullptr);
        wc.lpszClassName = L"Sp2PCSettings";
        wc.hCursor = LoadCursor(nullptr, IDC_ARROW);
        RegisterClassW(&wc);
        g_settings_window = CreateWindowExW(WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW, wc.lpszClassName,
            L"Settings", WS_POPUP, 0, 0, kPanelWidth, kPanelHeight, g_window, nullptr, wc.hInstance, nullptr);
        if (!g_settings_window) {
            log("PC settings: window creation failed");
            return;
        }
    }
    g_settings_click_blocked = (GetAsyncKeyState(VK_LBUTTON) & 0x8000) != 0;
    state.panel_open.store(true);
    mouse_refresh_capture();
    settings_panel_position();
    InvalidateRect(g_settings_window, nullptr, FALSE);
}
