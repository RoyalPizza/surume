#include "driver.hpp"
#include "git.hpp"
#include "gui.hpp"
#include "jobs.hpp"
#include "log.hpp"
#include "model.hpp"
#include "persistence.hpp"
#include "theme.hpp"
#include "imgui.h"
#include "imgui_impl_dx11.h"
#include "imgui_impl_win32.h"

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <d3d11.h>
#include <dwmapi.h>
#include <dxgi.h>
#include <shellapi.h>
#include <shlobj.h>
#include <shobjidl.h>
#include <psapi.h>

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <string>
#include <unordered_map>
#include <vector>

// Deliberately not declared in imgui_impl_win32.h, to keep <windows.h> out of that header
extern IMGUI_IMPL_API LRESULT ImGui_ImplWin32_WndProcHandler(HWND hwnd, UINT msg,
    WPARAM wparam, LPARAM lparam);

constexpr int INITIAL_WIDTH = 1280;
constexpr int INITIAL_HEIGHT = 800;
constexpr float MIN_WINDOW_HEIGHT = 300.0f; // at 100%
constexpr float TOP_RESIZE_BAND = 4.0f;     // pixels at the top of the title row that resize
constexpr int TITLE_ICON_SIZE = 64;         // pixels of the icon texture; drawn scaled down
constexpr WORD TITLE_ICON_BITS_PER_PIXEL = 32; // BGRA
constexpr UINT SWAP_CHAIN_BUFFER_COUNT = 2;
constexpr UINT REFRESH_RATE = 60;
constexpr int HEARTBEAT_FRAMES = 600;
constexpr INT_PTR SHELL_EXECUTE_SUCCESS_MIN = 32; // ShellExecute returns > 32 on success
constexpr const wchar_t* WINDOW_CLASS_NAME = L"SurumeWnd";
constexpr int TERMINAL_ARGS_SIZE = MAX_PATH * 2;
constexpr WORD APP_ICON_ID = 1; // ICON resource in surume.rc
constexpr DWORD OCCLUDED_POLL_MILLISECONDS = 250; // how often a hidden window checks again
constexpr DWORD DEVICE_RETRY_MILLISECONDS = 500;  // between attempts to recreate a lost GPU device
constexpr int ACTIVE_FRAMES = 3;                  // frames drawn after an event, so UI settles
constexpr DWORD CURSOR_BLINK_MILLISECONDS = 400; // redraw rate while a text field is focused
constexpr DWORD HOVER_POLL_MILLISECONDS = 100;   // redraw rate while hovering, for tooltips
constexpr float BASE_DPI = 96.0f;
constexpr ULONGLONG MILLISECONDS_PER_MINUTE = 60 * 1000;
constexpr float UI_FONT_SIZE = 17.0f; // also used for the monospace diff font
constexpr const wchar_t* UI_FONT_FILE = L"segoeui.ttf";
constexpr const wchar_t* MONO_FONT_FILE = L"consola.ttf";
constexpr const wchar_t* JAPANESE_FONT_FILE = L"YuGothR.ttc"; // merged in for CJK glyphs
constexpr const wchar_t* TEXTBOOK_FONT_FILE = L"UDDigiKyokashoN-R.ttc";
constexpr int TEXTBOOK_FACE = 1; // NP, the proportional face; face 0 is monospaced
// The textbook font draws \ as a yen sign and ~ as an overline; Segoe UI supplies those two
constexpr ImWchar TEXTBOOK_EXCLUDED_GLYPHS[] = { 0x5C, 0x5C, 0x7E, 0x7E, 0 };

struct Window
{
    HWND hwnd = nullptr;
    ID3D11Device* device = nullptr;
    ID3D11DeviceContext* device_context = nullptr;
    IDXGISwapChain* swap_chain = nullptr;
    ID3D11RenderTargetView* render_target_view = nullptr;
    int width = INITIAL_WIDTH;
    int height = INITIAL_HEIGHT;
    bool is_quit_requested = false;
    bool is_occluded = false; // minimized or fully covered; skip rendering
    bool was_activated = false; // the app regained focus; the repository may have changed
    bool has_pending_resize = false;
    int pending_width = 0;
    int pending_height = 0;
    float dpi_scale = 1.0f;
    float pending_dpi_scale = 0.0f; // non-zero when the window moved to a monitor with another DPI
    // The title row as the GUI last drew it, for WM_NCHITTEST, and the window button under the
    // mouse. The buttons are Windows' own hit-test codes, so their clicks come as non-client
    // mouse messages.
    TitleBar title_bar;
    WindowButton hovered_button = WindowButton::NONE;
    WindowButton pressed_button = WindowButton::NONE;
    ID3D11ShaderResourceView* icon_texture = nullptr;
    Theme theme = DEFAULT_THEME;
    std::string theme_setting;             // the settings key behind theme, to spot changes
    bool has_pending_theme_change = false; // the theme setting changed
    bool is_device_lost = false; // the GPU was reset or removed: recreate D3D before drawing
};

#ifdef SURUME_TOOLS
// Debug and profile builds take --screenshot <file.bmp> [--theme <key>] [--select <path>]:
// draw this many frames (so the repository loads and the UI settles), save the last one, and
// quit. --select opens that changed file's diff once the repository has loaded. Works while
// the PC is locked, when screen capture only sees a blank window.
// --profile <report.txt> waits for the repository (and the --select diff) to load, times the
// CPU work of PROFILE_FRAMES frames, writes startup and load times, frame times and memory to
// the report, and quits.
constexpr int SCREENSHOT_FRAMES = 90;
constexpr int PROFILE_FRAMES = 240;
constexpr double PROFILE_TIMEOUT_MS = 120000.0; // report whatever was reached by then
constexpr double BYTES_PER_MB = 1024.0 * 1024.0;
constexpr WORD BMP_SIGNATURE = 0x4D42; // "BM"
constexpr WORD BMP_BITS_PER_PIXEL = 32;

struct DebugOptions
{
    std::string screenshot_path; // empty: run normally
    std::string theme;           // empty: the theme from settings
    std::string select_path;     // empty: no file selected
    std::string profile_path;    // empty: no profiling
    std::string drive_path;      // empty: no UI script (see driver.hpp)
    std::string report_path;     // where the UI script's report goes
    std::string data_dir;        // empty: %APPDATA%\Surume\, else settings live here
};

// What --profile measured, in milliseconds since WinMain started unless noted
struct Profile
{
    LARGE_INTEGER start = {};
    LARGE_INTEGER frequency = {};
    double first_frame = 0.0;
    double repo_loaded = 0.0;
    double diff_loaded = 0.0;
    bool is_diff_wanted = false;
    std::vector<double> frame_times; // CPU time of gui_render and render, per frame
    double private_at_start = 0.0;   // MB of private memory at these points
    double private_after_window = 0.0;
    double private_after_first_frame = 0.0;
};

constexpr int PROFILE_LINE_SIZE = 96;
static std::vector<std::string> profile_job_lines; // every finished job, for --profile
#endif

// A font file mapped into memory once and shared by every font that uses it (the atlas
// doesn't own it). Mapped rather than read: only the pages the rasterizer touches take
// memory, and they're shared with every other program using the same font.
struct FontFile
{
    const wchar_t* name = nullptr;
    const void* data = nullptr; // nullptr if the file is missing
    size_t size = 0;
};

// Single window; window_proc needs to reach it
static Window main_window;

// The Git path the worker was last told to use, to spot a change in Settings
static std::string applied_git_path;

// When the next automatic fetch is due (GetTickCount64), and for which repository generation;
// 0 when auto-fetch is off or no repository is open
static ULONGLONG next_auto_fetch_tick = 0;
static int auto_fetch_generation = -1;

// Indexed by ThemeFont: the UI font each theme uses
static ImFont* theme_fonts[THEME_FONT_COUNT] = {};

// Mapped until the atlas is destroyed in window_shutdown
static FontFile segoe_file = { .name = UI_FONT_FILE };
static FontFile mono_file = { .name = MONO_FONT_FILE };
static FontFile japanese_file = { .name = JAPANESE_FONT_FILE };
static FontFile textbook_file = { .name = TEXTBOOK_FONT_FILE };

// -------------------------------------------------------------------------
// Text conversion
// -------------------------------------------------------------------------

static std::string to_utf8(const wchar_t* text)
{
    int len = WideCharToMultiByte(CP_UTF8, 0, text, -1, nullptr, 0, nullptr, nullptr);
    if (len <= 1)
    {
        return "";
    }

    std::string utf8(len, '\0');
    WideCharToMultiByte(CP_UTF8, 0, text, -1, utf8.data(), len, nullptr, nullptr);
    utf8.pop_back(); // terminator written by WideCharToMultiByte
    return utf8;
}

// Convert UTF-8 to a null-terminated UTF-16 buffer for Win32 W functions.
static std::vector<wchar_t> to_wide(const std::string& text)
{
    int len = MultiByteToWideChar(CP_UTF8, 0, text.c_str(), -1, nullptr, 0);
    if (len <= 0)
    {
        return std::vector<wchar_t>(1, L'\0');
    }

    std::vector<wchar_t> wide(len, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, text.c_str(), -1, wide.data(), len);
    return wide;
}

// -------------------------------------------------------------------------
// Window and D3D11
// -------------------------------------------------------------------------

static LRESULT calculate_client_area(HWND hwnd, WPARAM wparam, LPARAM lparam);
static LRESULT title_hit_test(HWND hwnd, LPARAM lparam);
static WindowButton window_button_from_hit(WPARAM hit);
static void press_window_button(HWND hwnd, WindowButton button);

static LRESULT WINAPI window_proc(HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam)
{
    if (ImGui_ImplWin32_WndProcHandler(hwnd, msg, wparam, lparam))
    {
        return true;
    }

    switch (msg)
    {
        case WM_NCCALCSIZE:
            return calculate_client_area(hwnd, wparam, lparam);

        case WM_NCHITTEST:
            return title_hit_test(hwnd, lparam);

        // Left to DefWindowProc, the window buttons' messages would draw old-style buttons
        case WM_NCMOUSEMOVE:
        {
            main_window.hovered_button = window_button_from_hit(wparam);
            if (main_window.pressed_button != main_window.hovered_button)
            {
                main_window.pressed_button = WindowButton::NONE;
            }
            TRACKMOUSEEVENT track = { sizeof(track), TME_LEAVE | TME_NONCLIENT, hwnd, 0 };
            TrackMouseEvent(&track);
            break;
        }

        case WM_NCMOUSELEAVE:
        case WM_MOUSEMOVE:
            main_window.hovered_button = WindowButton::NONE;
            main_window.pressed_button = WindowButton::NONE;
            break;

        case WM_NCLBUTTONDOWN:
        case WM_NCLBUTTONDBLCLK:
            if (window_button_from_hit(wparam) != WindowButton::NONE)
            {
                main_window.pressed_button = window_button_from_hit(wparam);
                return 0;
            }
            break;

        case WM_NCLBUTTONUP:
        {
            WindowButton button = window_button_from_hit(wparam);
            if (button == WindowButton::NONE)
            {
                break;
            }
            if (main_window.pressed_button == button)
            {
                press_window_button(hwnd, button);
            }
            main_window.pressed_button = WindowButton::NONE;
            return 0;
        }

        case WM_GETMINMAXINFO:
        {
            // Wide enough for the menus and the window buttons side by side
            MINMAXINFO* info = (MINMAXINFO*)lparam;
            const TitleBar& title = main_window.title_bar;
            RECT frame = { 0, 0, 0, 0 };
            AdjustWindowRectExForDpi(&frame, WS_OVERLAPPEDWINDOW, FALSE, 0, GetDpiForWindow(hwnd));
            LONG width = (LONG)(title.menus_end + WINDOW_BUTTON_COUNT * title.button_width) +
                (frame.right - frame.left);
            float scale = main_window.pending_dpi_scale != 0.0f ? main_window.pending_dpi_scale :
                main_window.dpi_scale;
            LONG height = (LONG)(MIN_WINDOW_HEIGHT * scale);
            info->ptMinTrackSize.x = std::max(info->ptMinTrackSize.x, width);
            info->ptMinTrackSize.y = std::max(info->ptMinTrackSize.y, height);
            return 0;
        }

        case WM_SIZE:
            if (wparam != SIZE_MINIMIZED)
            {
                main_window.has_pending_resize = true;
                main_window.pending_width = LOWORD(lparam);
                main_window.pending_height = HIWORD(lparam);
            }
            return 0;

        case WM_DPICHANGED:
        {
            // Rescale the title row's layout first: SetWindowPos sends WM_GETMINMAXINFO, and
            // hit tests use it until the next frame lays the row out again
            const RECT* suggested = (const RECT*)lparam;
            main_window.pending_dpi_scale = HIWORD(wparam) / BASE_DPI;
            TitleBar& title = main_window.title_bar;
            float ratio = main_window.pending_dpi_scale / main_window.dpi_scale;
            title.height *= ratio;
            title.menus_end *= ratio;
            title.button_width *= ratio;
            SetWindowPos(hwnd, nullptr, suggested->left, suggested->top,
                suggested->right - suggested->left, suggested->bottom - suggested->top,
                SWP_NOZORDER | SWP_NOACTIVATE);
            RECT client;
            GetClientRect(hwnd, &client);
            title.buttons_start = (float)client.right - WINDOW_BUTTON_COUNT * title.button_width;
            return 0;
        }

        case WM_SYSCOMMAND:
            // Keep Alt from opening the (nonexistent) system menu bar
            if ((wparam & 0xfff0) == SC_KEYMENU)
            {
                return 0;
            }
            break;

        case WM_ACTIVATEAPP:
            if (wparam)
            {
                main_window.was_activated = true;
            }
            break;

        case WM_CLOSE:
            // Leave the main loop; window_shutdown destroys the window after D3D is released
            main_window.is_quit_requested = true;
            return 0;

        case WM_DESTROY:
            PostQuitMessage(0);
            return 0;
    }

    return DefWindowProcW(hwnd, msg, wparam, lparam);
}

// -------------------------------------------------------------------------
// Title row: the GUI draws it where Windows' title bar was
// -------------------------------------------------------------------------

// A maximized window that fills its whole monitor counts as full screen, and an auto-hide
// taskbar on that monitor would then never slide out: leave it one pixel on its edge.
static void leave_room_for_taskbar(HWND hwnd, RECT& client)
{
    APPBARDATA state = { sizeof(state) };
    if ((SHAppBarMessage(ABM_GETSTATE, &state) & ABS_AUTOHIDE) == 0)
    {
        return;
    }
    MONITORINFO monitor = { sizeof(monitor) };
    if (!GetMonitorInfoW(MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST), &monitor))
    {
        return;
    }

    const UINT edges[] = { ABE_LEFT, ABE_TOP, ABE_RIGHT, ABE_BOTTOM };
    for (UINT edge : edges)
    {
        APPBARDATA bar = { sizeof(bar) };
        bar.uEdge = edge;
        bar.rc = monitor.rcMonitor;
        if (SHAppBarMessage(ABM_GETAUTOHIDEBAREX, &bar) == 0)
        {
            continue;
        }
        switch (edge)
        {
            case ABE_LEFT:
                client.left += 1;
                break;
            case ABE_TOP:
                client.top += 1;
                break;
            case ABE_RIGHT:
                client.right -= 1;
                break;
            default:
                client.bottom -= 1;
                break;
        }
    }
}

// WM_NCCALCSIZE: the client area covers the title bar; the side and bottom borders stay (they
// resize, and Windows draws the shadow around them). Maximized, the window's frame hangs off
// the screen, so the top moves down by the frame's thickness to keep the title row visible.
static LRESULT calculate_client_area(HWND hwnd, WPARAM wparam, LPARAM lparam)
{
    if (!wparam)
    {
        return DefWindowProcW(hwnd, WM_NCCALCSIZE, wparam, lparam);
    }

    NCCALCSIZE_PARAMS* parameters = (NCCALCSIZE_PARAMS*)lparam;
    LONG original_top = parameters->rgrc[0].top;
    LRESULT result = DefWindowProcW(hwnd, WM_NCCALCSIZE, wparam, lparam);
    if (result != 0)
    {
        return result;
    }

    parameters->rgrc[0].top = original_top;
    if (IsZoomed(hwnd))
    {
        UINT dpi = GetDpiForWindow(hwnd);
        parameters->rgrc[0].top += GetSystemMetricsForDpi(SM_CYFRAME, dpi) +
            GetSystemMetricsForDpi(SM_CXPADDEDBORDER, dpi);
        leave_room_for_taskbar(hwnd, parameters->rgrc[0]);
    }
    return 0;
}

// WM_NCHITTEST: what Windows should do with the mouse at a point. The borders are Windows'
// own; in the title row the window buttons are Windows' too (so Windows 11 shows its snap
// layouts on maximize), and the icon and the empty space after the menus drag the window. A
// thin band at the top resizes, as the title bar did.
static LRESULT title_hit_test(HWND hwnd, LPARAM lparam)
{
    LRESULT hit = DefWindowProcW(hwnd, WM_NCHITTEST, 0, lparam);
    if (hit != HTCLIENT)
    {
        return hit;
    }

    const TitleBar& title = main_window.title_bar;
    POINT point = { (short)LOWORD(lparam), (short)HIWORD(lparam) };
    ScreenToClient(hwnd, &point);
    float x = (float)point.x;
    float y = (float)point.y;
    if (y >= title.height)
    {
        return HTCLIENT;
    }

    RECT client;
    GetClientRect(hwnd, &client);
    float band = TOP_RESIZE_BAND * main_window.dpi_scale;
    if (!IsZoomed(hwnd) && y < band)
    {
        if (x < band * 2.0f)
        {
            return HTTOPLEFT;
        }
        if (x >= (float)client.right - band * 2.0f)
        {
            return HTTOPRIGHT;
        }
        return HTTOP;
    }

    if (title.button_width > 0.0f && x >= title.buttons_start)
    {
        const LRESULT codes[WINDOW_BUTTON_COUNT] = { HTMINBUTTON, HTMAXBUTTON, HTCLOSE };
        int index = (int)((x - title.buttons_start) / title.button_width);
        return codes[std::clamp(index, 0, WINDOW_BUTTON_COUNT - 1)];
    }

    // The icon and the space after the menus drag the window
    if (x < title.height || x >= title.menus_end)
    {
        return HTCAPTION;
    }
    return HTCLIENT;
}

static WindowButton window_button_from_hit(WPARAM hit)
{
    switch (hit)
    {
        case HTMINBUTTON:
            return WindowButton::MINIMIZE;
        case HTMAXBUTTON:
            return WindowButton::MAXIMIZE;
        case HTCLOSE:
            return WindowButton::CLOSE;
        default:
            return WindowButton::NONE;
    }
}

static void press_window_button(HWND hwnd, WindowButton button)
{
    switch (button)
    {
        case WindowButton::NONE:
            return;
        case WindowButton::MINIMIZE:
            ShowWindow(hwnd, SW_MINIMIZE);
            return;
        case WindowButton::MAXIMIZE:
            ShowWindow(hwnd, IsZoomed(hwnd) ? SW_RESTORE : SW_MAXIMIZE);
            return;
        case WindowButton::CLOSE:
            PostMessageW(hwnd, WM_CLOSE, 0, 0);
            return;
    }
}

// The exe's icon (resource APP_ICON_ID) as a texture for the title row. Returns false and
// leaves the row without an icon if any step fails.
static bool create_icon_texture(Window& window)
{
    HICON icon = (HICON)LoadImageW(GetModuleHandleW(nullptr), MAKEINTRESOURCEW(APP_ICON_ID),
        IMAGE_ICON, TITLE_ICON_SIZE, TITLE_ICON_SIZE, LR_DEFAULTCOLOR);
    if (icon == nullptr)
    {
        LOG_WARN("title icon: LoadImageW failed: %u", (unsigned)GetLastError());
        return false;
    }

    // Draw the icon into a 32-bit top-down DIB to get its pixels with alpha
    BITMAPINFO info = {};
    info.bmiHeader.biSize = sizeof(info.bmiHeader);
    info.bmiHeader.biWidth = TITLE_ICON_SIZE;
    info.bmiHeader.biHeight = -TITLE_ICON_SIZE;
    info.bmiHeader.biPlanes = 1;
    info.bmiHeader.biBitCount = TITLE_ICON_BITS_PER_PIXEL;
    info.bmiHeader.biCompression = BI_RGB;
    void* bits = nullptr;
    HDC screen = GetDC(nullptr);
    HDC dc = CreateCompatibleDC(screen);
    ReleaseDC(nullptr, screen);
    HBITMAP bitmap = CreateDIBSection(dc, &info, DIB_RGB_COLORS, &bits, nullptr, 0);
    bool is_drawn = false;
    if (bitmap != nullptr && bits != nullptr)
    {
        HGDIOBJ old_bitmap = SelectObject(dc, bitmap);
        is_drawn = DrawIconEx(dc, 0, 0, icon, TITLE_ICON_SIZE, TITLE_ICON_SIZE, 0, nullptr,
            DI_NORMAL) != 0;
        SelectObject(dc, old_bitmap);
    }
    DestroyIcon(icon);

    std::vector<unsigned char> pixels((size_t)TITLE_ICON_SIZE * TITLE_ICON_SIZE * 4);
    if (is_drawn)
    {
        // BGRA, premultiplied by DrawIconEx; ImGui wants straight RGBA
        const unsigned char* source = (const unsigned char*)bits;
        for (size_t i = 0; i < pixels.size(); i += 4)
        {
            unsigned char alpha = source[i + 3];
            pixels[i + 0] = alpha > 0 ? (unsigned char)(source[i + 2] * 255 / alpha) : 0;
            pixels[i + 1] = alpha > 0 ? (unsigned char)(source[i + 1] * 255 / alpha) : 0;
            pixels[i + 2] = alpha > 0 ? (unsigned char)(source[i + 0] * 255 / alpha) : 0;
            pixels[i + 3] = alpha;
        }
    }
    if (bitmap != nullptr)
    {
        DeleteObject(bitmap);
    }
    DeleteDC(dc);
    if (!is_drawn)
    {
        LOG_WARN("title icon: could not draw the icon");
        return false;
    }

    D3D11_TEXTURE2D_DESC description = {};
    description.Width = TITLE_ICON_SIZE;
    description.Height = TITLE_ICON_SIZE;
    description.MipLevels = 1;
    description.ArraySize = 1;
    description.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    description.SampleDesc.Count = 1;
    description.Usage = D3D11_USAGE_IMMUTABLE;
    description.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    D3D11_SUBRESOURCE_DATA data = {};
    data.pSysMem = pixels.data();
    data.SysMemPitch = TITLE_ICON_SIZE * 4;
    ID3D11Texture2D* texture = nullptr;
    HRESULT hr = window.device->CreateTexture2D(&description, &data, &texture);
    if (FAILED(hr) || texture == nullptr)
    {
        LOG_WARN("title icon: CreateTexture2D failed: HRESULT 0x%08X", (unsigned)hr);
        return false;
    }
    hr = window.device->CreateShaderResourceView(texture, nullptr, &window.icon_texture);
    texture->Release();
    if (FAILED(hr))
    {
        LOG_WARN("title icon: CreateShaderResourceView failed: HRESULT 0x%08X", (unsigned)hr);
        window.icon_texture = nullptr;
        return false;
    }
    return true;
}

static bool create_device(Window& window)
{
    DXGI_SWAP_CHAIN_DESC description = {};
    description.BufferCount = SWAP_CHAIN_BUFFER_COUNT;
    description.BufferDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    description.BufferDesc.RefreshRate = { REFRESH_RATE, 1 };
    description.Flags = DXGI_SWAP_CHAIN_FLAG_ALLOW_MODE_SWITCH;
    description.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    description.OutputWindow = window.hwnd;
    description.SampleDesc = { 1, 0 };
    description.Windowed = TRUE;
    // Flip model: the compositor uses our buffers directly. Measured on an Intel GPU, the old
    // blit model costs about 8 MB more, and flip presents with less copying.
    description.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;

    // Every Direct3D call is made on the UI thread
    UINT flags = D3D11_CREATE_DEVICE_SINGLETHREADED;
#ifdef SURUME_DEBUG
    flags |= D3D11_CREATE_DEVICE_DEBUG;
#endif

    D3D_FEATURE_LEVEL feature_level;
    const D3D_FEATURE_LEVEL levels[] = { D3D_FEATURE_LEVEL_11_0 };
    HRESULT hr = D3D11CreateDeviceAndSwapChain(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr,
        flags, levels, 1, D3D11_SDK_VERSION, &description, &window.swap_chain,
        &window.device, &feature_level, &window.device_context);
    if (FAILED(hr))
    {
        LOG_ERROR("D3D11CreateDeviceAndSwapChain failed: HRESULT 0x%08X", (unsigned)hr);
        return false;
    }

    LOG_INFO("D3D11 device created, feature level 0x%04X", (unsigned)feature_level);
    return true;
}

static bool create_render_target(Window& window)
{
    ID3D11Texture2D* back_buffer = nullptr;
    HRESULT hr = window.swap_chain->GetBuffer(0, IID_PPV_ARGS(&back_buffer));
    if (FAILED(hr) || back_buffer == nullptr)
    {
        LOG_ERROR("GetBuffer failed: HRESULT 0x%08X", (unsigned)hr);
        return false;
    }

    hr = window.device->CreateRenderTargetView(back_buffer, nullptr, &window.render_target_view);
    back_buffer->Release();
    if (FAILED(hr) || window.render_target_view == nullptr)
    {
        LOG_ERROR("CreateRenderTargetView failed: HRESULT 0x%08X", (unsigned)hr);
        return false;
    }
    return true;
}

static void destroy_render_target(Window& window)
{
    if (window.render_target_view != nullptr)
    {
        window.render_target_view->Release();
        window.render_target_view = nullptr;
    }
}

// Map a font from the Windows fonts folder into file. Returns false if it's missing.
static bool map_font_file(FontFile& file)
{
    wchar_t path[MAX_PATH] = {};
    UINT len = GetWindowsDirectoryW(path, MAX_PATH);
    if (len == 0 || len >= MAX_PATH)
    {
        return false;
    }
    wcscat_s(path, MAX_PATH, L"\\Fonts\\");
    wcscat_s(path, MAX_PATH, file.name);

    HANDLE handle = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING,
        FILE_ATTRIBUTE_NORMAL, nullptr);
    if (handle == INVALID_HANDLE_VALUE)
    {
        LOG_WARN("font not found: %ls", file.name);
        return false;
    }
    LARGE_INTEGER size = {};
    HANDLE mapping = nullptr;
    if (GetFileSizeEx(handle, &size) && size.QuadPart > 0)
    {
        mapping = CreateFileMappingW(handle, nullptr, PAGE_READONLY, 0, 0, nullptr);
    }
    if (mapping != nullptr)
    {
        file.data = MapViewOfFile(mapping, FILE_MAP_READ, 0, 0, 0);
        CloseHandle(mapping); // the view keeps the mapping alive
    }
    CloseHandle(handle);

    if (file.data == nullptr)
    {
        LOG_WARN("font could not be mapped: %ls", file.name);
        return false;
    }
    file.size = (size_t)size.QuadPart;
    return true;
}

// Unmap a font after the ImGui context (and with it the atlas) is destroyed.
static void unmap_font_file(FontFile& file)
{
    if (file.data != nullptr)
    {
        UnmapViewOfFile(file.data);
        file.data = nullptr;
        file.size = 0;
    }
}

// Add a font from a file mapped by map_font_file, or merge it into the last font added.
// Returns nullptr if the file is missing.
static ImFont* add_font(const FontFile& file, int face, const ImWchar* excluded, bool is_merged)
{
    if (file.data == nullptr)
    {
        return nullptr;
    }

    ImFontConfig config;
    config.FontDataOwnedByAtlas = false;
    config.FontNo = (ImU32)face;
    config.GlyphExcludeRanges = excluded;
    config.MergeMode = is_merged;
    return ImGui::GetIO().Fonts->AddFontFromMemoryTTF((void*)file.data, (int)file.size,
        UI_FONT_SIZE, &config);
}

// Fonts[0] Segoe UI and Fonts[1] the monospace font the GUI uses for diffs, each with Yu
// Gothic merged in for Japanese and Chinese; then the textbook font, with Segoe UI and Yu
// Gothic merged in. Falls back to ImGui's built-in font, and Segoe UI for the textbook font.
static void load_fonts()
{
    map_font_file(segoe_file);
    map_font_file(mono_file);
    map_font_file(japanese_file);
    map_font_file(textbook_file);
    ImFontAtlas* atlas = ImGui::GetIO().Fonts;

    ImFont* segoe = add_font(segoe_file, 0, nullptr, false);
    if (segoe == nullptr)
    {
        segoe = atlas->AddFontDefault();
    }
    add_font(japanese_file, 0, nullptr, true);

    if (add_font(mono_file, 0, nullptr, false) == nullptr)
    {
        atlas->AddFontDefault();
    }
    add_font(japanese_file, 0, nullptr, true);

    ImFont* textbook = add_font(textbook_file, TEXTBOOK_FACE, TEXTBOOK_EXCLUDED_GLYPHS, false);
    if (textbook != nullptr)
    {
        add_font(segoe_file, 0, nullptr, true);
        add_font(japanese_file, 0, nullptr, true);
    }
    else
    {
        textbook = segoe;
    }

    theme_fonts[(int)ThemeFont::SEGOE] = segoe;
    theme_fonts[(int)ThemeFont::TEXTBOOK] = textbook;
}

// Set the theme's style, colours and font, scaled for the window's DPI.
static void apply_style(const Window& window)
{
    theme_apply(window.theme, window.dpi_scale);
    ImGui::GetIO().FontDefault = theme_fonts[(int)theme_colors().font];
}

// Dark or light window frame (the thin border Windows still draws) to match the theme.
static void apply_title_bar(const Window& window)
{
    BOOL is_dark = theme_colors().is_light ? FALSE : TRUE;
    DwmSetWindowAttribute(window.hwnd, DWMWA_USE_IMMERSIVE_DARK_MODE, &is_dark, sizeof(is_dark));
}

// The theme the settings name, or the default for a missing or unknown key.
static Theme theme_from_settings(const AppSettings& settings)
{
    Theme theme = DEFAULT_THEME;
    if (!theme_from_key(settings.theme, theme))
    {
        LOG_INFO("unknown theme '%s', using %s", settings.theme.c_str(), theme_name(theme));
    }
    return theme;
}

static bool window_init(Window& window, const wchar_t* title)
{
    HRESULT hr = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    if (FAILED(hr))
    {
        LOG_ERROR("CoInitializeEx failed: HRESULT 0x%08X", (unsigned)hr);
        return false;
    }

    WNDCLASSEXW window_class = {};
    window_class.cbSize = sizeof(window_class);
    window_class.style = CS_CLASSDC;
    window_class.lpfnWndProc = window_proc;
    window_class.hInstance = GetModuleHandleW(nullptr);
    window_class.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    window_class.hIcon = LoadIconW(window_class.hInstance, MAKEINTRESOURCEW(APP_ICON_ID));
    window_class.hIconSm = (HICON)LoadImageW(window_class.hInstance,
        MAKEINTRESOURCEW(APP_ICON_ID), IMAGE_ICON, GetSystemMetrics(SM_CXSMICON),
        GetSystemMetrics(SM_CYSMICON), LR_DEFAULTCOLOR | LR_SHARED);
    window_class.lpszClassName = WINDOW_CLASS_NAME;
    if (!RegisterClassExW(&window_class))
    {
        LOG_ERROR("RegisterClassExW failed: %u", (unsigned)GetLastError());
        return false;
    }

    POINT origin = { 0, 0 };
    window.dpi_scale = ImGui_ImplWin32_GetDpiScaleForMonitor(
        MonitorFromPoint(origin, MONITOR_DEFAULTTOPRIMARY));
    window.width = (int)(INITIAL_WIDTH * window.dpi_scale);
    window.height = (int)(INITIAL_HEIGHT * window.dpi_scale);
    window.hwnd = CreateWindowExW(0, WINDOW_CLASS_NAME, title, WS_OVERLAPPEDWINDOW,
        CW_USEDEFAULT, CW_USEDEFAULT, window.width, window.height,
        nullptr, nullptr, window_class.hInstance, nullptr);
    if (window.hwnd == nullptr)
    {
        LOG_ERROR("CreateWindowExW failed: %u", (unsigned)GetLastError());
        return false;
    }

    // CW_USEDEFAULT may open on another monitor than the primary one: take its scale
    float window_scale = (float)GetDpiForWindow(window.hwnd) / BASE_DPI;
    if (window_scale != window.dpi_scale)
    {
        window.dpi_scale = window_scale;
        window.width = (int)(INITIAL_WIDTH * window.dpi_scale);
        window.height = (int)(INITIAL_HEIGHT * window.dpi_scale);
        SetWindowPos(window.hwnd, nullptr, 0, 0, window.width, window.height,
            SWP_NOMOVE | SWP_NOZORDER | SWP_NOACTIVATE);
    }

    if (!create_device(window) || !create_render_target(window))
    {
        return false;
    }

    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.IniFilename = nullptr; // layout is app-owned and persisted in settings.toml
    load_fonts();
    apply_style(window);
    apply_title_bar(window); // before showing, so the frame never flashes another colour
    create_icon_texture(window);
    // WM_NCCALCSIZE drops the title bar: have the frame recalculated before showing
    SetWindowPos(window.hwnd, nullptr, 0, 0, 0, 0,
        SWP_FRAMECHANGED | SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
    ShowWindow(window.hwnd, SW_SHOWDEFAULT);
    UpdateWindow(window.hwnd);
    if (!ImGui_ImplWin32_Init(window.hwnd) ||
        !ImGui_ImplDX11_Init(window.device, window.device_context))
    {
        LOG_ERROR("ImGui backend init failed");
        return false;
    }

    LOG_INFO("window_init complete, ImGui %s, DPI scale %.2f", ImGui::GetVersion(),
        window.dpi_scale);
    return true;
}

static void pump_messages(Window& window)
{
    MSG msg;
    while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE))
    {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
        if (msg.message == WM_QUIT)
        {
            window.is_quit_requested = true;
        }
    }
}

static void handle_dpi_change(Window& window)
{
    if (window.pending_dpi_scale == 0.0f)
    {
        return;
    }

    window.dpi_scale = window.pending_dpi_scale;
    window.pending_dpi_scale = 0.0f;
    apply_style(window);
    LOG_INFO("DPI scale changed to %.2f", window.dpi_scale);
}

static void handle_theme_change(Window& window)
{
    if (!window.has_pending_theme_change)
    {
        return;
    }

    window.has_pending_theme_change = false;
    apply_style(window);
    apply_title_bar(window);
    LOG_INFO("theme changed to %s", theme_name(window.theme));
}

static bool is_device_loss(HRESULT hr)
{
    return hr == DXGI_ERROR_DEVICE_REMOVED || hr == DXGI_ERROR_DEVICE_RESET;
}

static void handle_resize(Window& window)
{
    if (!window.has_pending_resize)
    {
        return;
    }

    LOG_INFO("handle_resize: %dx%d -> %dx%d",
        window.width, window.height, window.pending_width, window.pending_height);
    window.has_pending_resize = false;
    window.width = window.pending_width;
    window.height = window.pending_height;

    destroy_render_target(window);
    HRESULT hr = window.swap_chain->ResizeBuffers(0, (UINT)window.width, (UINT)window.height,
        DXGI_FORMAT_UNKNOWN, 0);
    if (FAILED(hr))
    {
        LOG_ERROR("ResizeBuffers failed: HRESULT 0x%08X", (unsigned)hr);
        window.is_device_lost = is_device_loss(hr);
        return;
    }
    create_render_target(window);
}

static void begin_frame(AppState& state)
{
    ImGui_ImplDX11_NewFrame();
    ImGui_ImplWin32_NewFrame();
#ifdef SURUME_TOOLS
    driver_before_frame(state, main_window.hwnd); // after the backend, so its input wins
#else
    (void)state;
#endif
    ImGui::NewFrame();
}

// Draw the frame into the back buffer.
static void render(Window& window)
{
    ImGui::Render();
    if (window.render_target_view == nullptr)
    {
        return; // the device is being recreated
    }

    window.device_context->OMSetRenderTargets(1, &window.render_target_view, nullptr);
    const ImVec4& clear = ImGui::GetStyle().Colors[ImGuiCol_WindowBg];
    const float clear_color[4] = { clear.x, clear.y, clear.z, 1.0f };
    window.device_context->ClearRenderTargetView(window.render_target_view, clear_color);
    ImGui_ImplDX11_RenderDrawData(ImGui::GetDrawData());
}

static void present(Window& window)
{
    HRESULT hr = window.swap_chain->Present(1, 0);
    window.is_occluded = hr == DXGI_STATUS_OCCLUDED;
    window.is_device_lost = is_device_loss(hr);
    if (FAILED(hr))
    {
        LOG_ERROR("Present failed: HRESULT 0x%08X", (unsigned)hr);
    }
}

// After a driver update or GPU reset: a new device, swap chain and render target, and the
// ImGui renderer and icon on top of them (ImGui recreates its font textures by itself).
// Returns false if the GPU isn't back yet; the loop tries again.
static bool recreate_device(Window& window)
{
    LOG_WARN("recreating the Direct3D device");
    ImGui_ImplDX11_Shutdown();
    if (window.icon_texture != nullptr)
    {
        window.icon_texture->Release();
        window.icon_texture = nullptr;
    }
    destroy_render_target(window);
    if (window.swap_chain != nullptr)
    {
        window.swap_chain->Release();
        window.swap_chain = nullptr;
    }
    if (window.device_context != nullptr)
    {
        window.device_context->Release();
        window.device_context = nullptr;
    }
    if (window.device != nullptr)
    {
        window.device->Release();
        window.device = nullptr;
    }

    if (!create_device(window) || !create_render_target(window) ||
        !ImGui_ImplDX11_Init(window.device, window.device_context))
    {
        return false;
    }
    create_icon_texture(window);
    window.is_device_lost = false;
    return true;
}

// While minimized, Present returns immediately instead of waiting for vsync, so the loop
// would spin. Returns true if the window is still occluded and this frame should be skipped.
static bool is_still_occluded(Window& window)
{
    if (!window.is_occluded)
    {
        return false;
    }
    if (window.swap_chain->Present(0, DXGI_PRESENT_TEST) == DXGI_STATUS_OCCLUDED)
    {
        return true; // wait_for_events checks again after OCCLUDED_POLL_MILLISECONDS
    }
    window.is_occluded = false;
    return false;
}

static void window_shutdown(Window& window)
{
    ImGui_ImplDX11_Shutdown();
    ImGui_ImplWin32_Shutdown();
    ImGui::DestroyContext();
    unmap_font_file(segoe_file);
    unmap_font_file(mono_file);
    unmap_font_file(japanese_file);
    unmap_font_file(textbook_file);

    if (window.icon_texture != nullptr)
    {
        window.icon_texture->Release();
        window.icon_texture = nullptr;
    }

    destroy_render_target(window);
    if (window.swap_chain != nullptr)
    {
        window.swap_chain->Release();
        window.swap_chain = nullptr;
    }
    if (window.device_context != nullptr)
    {
        window.device_context->Release();
        window.device_context = nullptr;
    }
    if (window.device != nullptr)
    {
        window.device->Release();
        window.device = nullptr;
    }

    if (window.hwnd != nullptr)
    {
        DestroyWindow(window.hwnd);
        window.hwnd = nullptr;
    }
    UnregisterClassW(WINDOW_CLASS_NAME, GetModuleHandleW(nullptr));
    CoUninitialize();
}

// -------------------------------------------------------------------------
// Shell
// -------------------------------------------------------------------------

// A scripted UI run (--drive) mustn't open Explorer or terminals: log what was asked for
// instead. (The editor still runs: a script sets a stand-in one.) Returns true when the
// action is skipped.
static bool is_shell_skipped(const char* action, const std::string& path)
{
#ifdef SURUME_TOOLS
    if (driver_is_running())
    {
        LOG_INFO("driver: skipped %s '%s'", action, path.c_str());
        return true;
    }
#else
    (void)action;
    (void)path;
#endif
    return false;
}

// Show the folder picker, starting in start_folder when it exists (empty: the dialog's own
// choice, usually the last folder used). Returns false if cancelled or failed; UTF-8 paths.
static bool pick_folder(HWND parent, const wchar_t* title, const std::string& start_folder,
    std::string& folder)
{
#ifdef SURUME_TOOLS
    if (driver_is_running())
    {
        return driver_take_folder_answer(folder); // a real picker would block the script
    }
#endif
    IFileDialog* dialog = nullptr;
    HRESULT hr = CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER,
        IID_PPV_ARGS(&dialog));
    if (FAILED(hr))
    {
        LOG_ERROR("CoCreateInstance(IFileDialog) failed: HRESULT 0x%08X", (unsigned)hr);
        return false;
    }

    DWORD options = 0;
    if (SUCCEEDED(dialog->GetOptions(&options)))
    {
        dialog->SetOptions(options | FOS_PICKFOLDERS | FOS_FORCEFILESYSTEM);
    }
    dialog->SetTitle(title);
    if (!start_folder.empty())
    {
        IShellItem* start = nullptr;
        if (SUCCEEDED(SHCreateItemFromParsingName(to_wide(start_folder).data(), nullptr,
            IID_PPV_ARGS(&start))))
        {
            dialog->SetFolder(start);
            start->Release();
        }
        else
        {
            LOG_WARN("default open folder not found: '%s'", start_folder.c_str());
        }
    }

    bool is_picked = false;
    hr = dialog->Show(parent);
    if (SUCCEEDED(hr))
    {
        IShellItem* item = nullptr;
        if (SUCCEEDED(dialog->GetResult(&item)))
        {
            PWSTR path = nullptr;
            if (SUCCEEDED(item->GetDisplayName(SIGDN_FILESYSPATH, &path)))
            {
                folder = to_utf8(path);
                is_picked = true;
                CoTaskMemFree(path);
            }
            item->Release();
        }
    }
    else if (hr != HRESULT_FROM_WIN32(ERROR_CANCELLED))
    {
        LOG_ERROR("IFileDialog::Show failed: HRESULT 0x%08X", (unsigned)hr);
    }

    dialog->Release();
    return is_picked;
}

// Open path (a file, or the repository folder) in the external editor, or a file in its
// default app when no editor is set. Reports a failure in the status line.
static void open_in_editor(AppState& state, const std::string& path)
{
    LOG_INFO("open_in_editor '%s'", path.c_str());
    const std::string& editor = state.settings.editor_path;
    HINSTANCE result;
    if (editor.empty())
    {
        result = ShellExecuteW(nullptr, L"open", to_wide(path).data(), nullptr,
            to_wide(state.active_repo).data(), SW_SHOWNORMAL);
    }
    else
    {
        std::string arguments = "\"" + path + "\"";
        result = ShellExecuteW(nullptr, L"open", to_wide(editor).data(),
            to_wide(arguments).data(), to_wide(state.active_repo).data(), SW_SHOWNORMAL);
    }
    if ((INT_PTR)result <= SHELL_EXECUTE_SUCCESS_MIN)
    {
        state.status_message = editor.empty() ? "Windows has no app to open " + path :
            "Could not start the editor: " + editor;
        state.status_details.clear();
    }
}

static void open_in_explorer(const std::string& path)
{
    LOG_INFO("open_in_explorer '%s'", path.c_str());
    if (is_shell_skipped("open_in_explorer", path))
    {
        return;
    }
    std::vector<wchar_t> wide_path = to_wide(path);
    ShellExecuteW(nullptr, L"explore", wide_path.data(), nullptr, nullptr, SW_SHOWDEFAULT);
}

// Open Explorer on the folder containing path, with the file selected.
static void show_in_explorer(const std::string& path)
{
    if (is_shell_skipped("show_in_explorer", path))
    {
        return;
    }
    std::string windows_path = path;
    for (char& c : windows_path)
    {
        if (c == '/')
        {
            c = '\\';
        }
    }
    std::vector<wchar_t> args = to_wide("/select,\"" + windows_path + "\"");
    ShellExecuteW(nullptr, L"open", L"explorer.exe", args.data(), nullptr, SW_SHOWDEFAULT);
}

static void open_in_terminal(HWND parent, const std::string& path)
{
    LOG_INFO("open_in_terminal '%s'", path.c_str());
    if (is_shell_skipped("open_in_terminal", path))
    {
        return;
    }
    std::vector<wchar_t> wide_path = to_wide(path);

    // Prefer Windows Terminal, fall back to cmd.exe
    // A trailing backslash would escape the closing quote ("D:\"): double it. wt splits
    // commands at ';': escape those.
    std::string folder = path;
    if (!folder.empty() && folder.back() == '\\')
    {
        folder += '\\';
    }
    std::string escaped;
    for (char c : folder)
    {
        if (c == ';')
        {
            escaped += '\\';
        }
        escaped += c;
    }
    wchar_t terminal_args[TERMINAL_ARGS_SIZE] = {};
    swprintf_s(terminal_args, L"-d \"%s\"", to_wide(escaped).data());
    HINSTANCE result = ShellExecuteW(parent, L"open", L"wt.exe", terminal_args, nullptr,
        SW_SHOWDEFAULT);
    if ((INT_PTR)result > SHELL_EXECUTE_SUCCESS_MIN)
    {
        return;
    }

    LOG_DEBUG("Windows Terminal not found, falling back to cmd.exe");
    ShellExecuteW(parent, L"open", L"cmd.exe", nullptr, wide_path.data(), SW_SHOWDEFAULT);
}

// Returns %APPDATA%\Surume\ as UTF-8, creating it if missing. Empty on failure.
static std::string get_app_data_dir()
{
    wchar_t path[MAX_PATH] = {};
    if (FAILED(SHGetFolderPathW(nullptr, CSIDL_APPDATA, nullptr, 0, path)))
    {
        return "";
    }

    wcscat_s(path, MAX_PATH, L"\\Surume\\");
    CreateDirectoryW(path, nullptr);
    return to_utf8(path);
}

// -------------------------------------------------------------------------
// App
// -------------------------------------------------------------------------

// Have the worker look at each recent repository on disk (see JobKind::CHECK_RECENT). The
// marks shown until then follow the list as it changes.
static void check_recent_repos(AppState& state)
{
    state.recent_repo_problems.resize(state.recent_repos.size());
    Job job;
    job.kind = JobKind::CHECK_RECENT;
    job.paths = state.recent_repos;
    jobs_push(job);
}

static Job make_job(const AppState& state, JobKind kind)
{
    Job job;
    job.kind = kind;
    job.generation = state.repo_generation;
    job.repo_path = state.active_repo;
    return job;
}

// Validate and load path on the worker. failure_message is shown if it isn't a repo root.
static void queue_open_repo(const AppState& state, const std::string& path,
    const std::string& failure_message)
{
    Job job = make_job(state, JobKind::OPEN_REPO);
    job.text = path;
    job.text2 = failure_message;
    jobs_push(job);
}

static void push_request(AppState& state, RequestKind kind)
{
    Request request;
    request.kind = kind;
    state.requests.push_back(request);
}

// Settings are already loaded: the window needed the theme before it opened.
static void app_init(AppState& state)
{
    Job find_git = make_job(state, JobKind::FIND_GIT);
    find_git.text = state.settings.git_path;
    jobs_push(find_git);
    applied_git_path = state.settings.git_path;

    // Restore the last active repository once the worker has checked for Git
    if (!state.restore_repo.empty())
    {
        queue_open_repo(state, state.restore_repo, "Last repository is no longer available.");
    }
}

static void queue_diff(const AppState& state)
{
    for (const FileStatus& file : state.repo.files)
    {
        if (file.path == state.selected_file_path)
        {
            Job job = make_job(state, JobKind::LOAD_DIFF);
            job.file = file;
            jobs_push(job);
            return;
        }
    }
}

// Take a new snapshot. Keep the file selection if the file is still changed and reload its
// diff, since the file may have changed too.
// Forget unticks for files that are no longer changed, so a file that changes again later
// starts ticked like any new change.
static void clear_diff(DiffView& view)
{
    view = {};
}

// Load a diff for drawing: split into lines, and the checks the GUI would otherwise repeat
// on every frame over the whole text.
static void set_diff(DiffView& view, const std::string& text)
{
    view = {};
    view.text = text;
    git_parse_diff_lines(view.text, view.lines, view.max_columns);

    // Git prints "Binary files a/x and b/x differ" instead of hunks for binary changes
    bool has_binary_line = text.rfind("Binary files ", 0) == 0 ||
        text.find("\nBinary files ") != std::string::npos;
    view.is_binary = has_binary_line && text.find("\n@@") == std::string::npos;

    // Whole-file changes can't be cut into lines (see git_build_partial_patch)
    constexpr const char* WHOLE_FILE_HEADERS[] = { "new file", "deleted file", "rename ",
        "similarity", "copy ", "Binary files" };
    view.is_whole_file = view.is_binary;
    for (const DiffLine& line : view.lines)
    {
        bool is_change = line.kind == DiffLineKind::ADDED || line.kind == DiffLineKind::REMOVED;
        view.has_changes = view.has_changes || is_change;
        if (line.kind != DiffLineKind::HEADER)
        {
            continue;
        }
        for (const char* header : WHOLE_FILE_HEADERS)
        {
            if (view.text.compare(line.start, strlen(header), header) == 0)
            {
                view.is_whole_file = true;
            }
        }
    }
}

static void clear_history_selection(AppState& state)
{
    state.selected_commit_hash.clear();
    state.commit_details = {};
    state.selected_commit_file.clear();
    clear_diff(state.commit_diff);
}

static void prune_unticked(AppState& state)
{
    std::unordered_map<std::string, bool> kept;
    std::unordered_map<std::string, LineSelection> kept_lines;
    for (const FileStatus& file : state.repo.files)
    {
        if (state.unticked_paths.count(file.path) != 0)
        {
            kept[file.path] = true;
        }
        auto selection = state.line_selections.find(file.path);
        if (selection != state.line_selections.end())
        {
            kept_lines[file.path] = selection->second;
        }
    }
    state.unticked_paths.swap(kept);
    state.line_selections.swap(kept_lines);
}

static void clear_commit_text(AppState& state)
{
    state.commit_summary[0] = '\0';
    state.commit_description[0] = '\0';
}

// Split a commit message into the summary (first line) and description (after the blank
// line that follows it).
static void set_commit_text(AppState& state, const std::string& message)
{
    size_t line_end = message.find('\n');
    std::string summary = message.substr(0, line_end);
    std::string description;
    if (line_end != std::string::npos)
    {
        size_t body = message.find_first_not_of('\n', line_end);
        if (body != std::string::npos)
        {
            description = message.substr(body);
        }
    }
    strncpy_s(state.commit_summary, summary.c_str(), sizeof(state.commit_summary) - 1);
    strncpy_s(state.commit_description, description.c_str(),
        sizeof(state.commit_description) - 1);
}

// Keep the selected stash if it still exists (reload its diff; refs shift as stashes come and
// go), otherwise clear it.
static void keep_stash_selection(AppState& state)
{
    if (state.selected_stash_ref.empty())
    {
        return;
    }
    // stash@{N} names a position: keep the selection only while it is still the stash the
    // pane offers (the current branch's newest), or Restore could pop a different one
    for (const StashInfo& stash : state.repo.stashes)
    {
        if (stash.branch != state.repo.head.name)
        {
            continue;
        }
        if (stash.ref == state.selected_stash_ref)
        {
            Job job = make_job(state, JobKind::LOAD_STASH_DIFF);
            job.text = stash.ref;
            jobs_push(job);
            return;
        }
        break;
    }
    state.selected_stash_ref.clear();
    clear_diff(state.stash_diff);
}

static void apply_snapshot(AppState& state, const RepoSnapshot& snapshot)
{
    // Selected lines are changes against HEAD: a new HEAD (commit, pull, switch) voids them
    std::string old_head = state.repo.commits.empty() ? "" : state.repo.commits[0].full_hash;
    std::string new_head = snapshot.commits.empty() ? "" : snapshot.commits[0].full_hash;
    if (old_head != new_head || state.repo.head.name != snapshot.head.name)
    {
        state.line_selections.clear();
    }
    state.repo = snapshot;
    prune_unticked(state);

    // Files with picked lines that aren't on screen: reload their diffs to catch edits
    for (const FileStatus& file : state.repo.files)
    {
        if (file.path != state.selected_file_path && state.line_selections.count(file.path) != 0)
        {
            Job job = make_job(state, JobKind::LOAD_DIFF);
            job.file = file;
            jobs_push(job);
        }
    }
    keep_stash_selection(state);
    if (state.selected_file_path.empty())
    {
        return;
    }

    for (const FileStatus& file : state.repo.files)
    {
        if (file.path == state.selected_file_path)
        {
            queue_diff(state);
            return;
        }
    }
    state.selected_file_path.clear();
    clear_diff(state.diff);
}

static void apply_open_repo(AppState& state, const JobResult& result)
{
    const std::string& root = result.repo_path;
    size_t slash = root.find_last_of("\\/");
    if (root == state.active_repo)
    {
        // The same repository again: just a fresh snapshot, so results in flight still count
        apply_snapshot(state, result.snapshot);
        return;
    }
    state.active_repo = root;
    state.active_repo_name = slash != std::string::npos ? root.substr(slash + 1) : root;
    ++state.repo_generation;
    auto old_position = std::find(state.recent_repos.begin(), state.recent_repos.end(), root);
    if (old_position != state.recent_repos.end())
    {
        size_t index = old_position - state.recent_repos.begin();
        state.recent_repos.erase(old_position);
        if (index < state.recent_repo_problems.size())
        {
            state.recent_repo_problems.erase(state.recent_repo_problems.begin() + index);
        }
    }
    state.recent_repos.insert(state.recent_repos.begin(), root);
    state.recent_repo_problems.insert(state.recent_repo_problems.begin(), "");
    check_recent_repos(state);
    state.selected_file_path.clear();
    clear_diff(state.diff);
    state.status_message.clear();
    state.status_details.clear();
    state.unticked_paths.clear();
    state.line_selections.clear();
    state.selected_stash_ref.clear();
    clear_diff(state.stash_diff);
    state.is_amend = false;
    state.is_last_commit_pushed = false;
    clear_history_selection(state);
    clear_commit_text(state);
    state.repo = result.snapshot;
    push_request(state, RequestKind::SAVE_SETTINGS);
    LOG_INFO("open_repo: name='%s' branch='%s'", state.active_repo_name.c_str(),
        state.repo.head.name.c_str());
}

static std::string first_line(const std::string& text)
{
    size_t end = text.find('\n');
    return end == std::string::npos ? text : text.substr(0, end);
}

static const char* failure_prefix(JobKind kind)
{
    switch (kind)
    {
        case JobKind::COMMIT:
            return "Commit failed: ";
        case JobKind::CHECKOUT_BRANCH:
            return "Checkout failed: ";
        case JobKind::CREATE_BRANCH:
            return "Could not create branch: ";
        case JobKind::DELETE_BRANCH:
            return "Could not delete branch: ";
        case JobKind::DISCARD:
            return "Could not discard changes: ";
        case JobKind::STASH:
            return "Could not stash: ";
        case JobKind::STASH_AND_CHECKOUT:
            return "Could not stash and switch: ";
        case JobKind::STASH_POP:
            return "Could not restore the stash: ";
        case JobKind::STASH_DROP:
            return "Could not discard the stash: ";
        case JobKind::LOAD_STASH_DIFF:
            return "";
        case JobKind::FETCH:
            return "Fetch failed: ";
        case JobKind::PULL:
            return "Pull failed: ";
        case JobKind::PUSH:
            return "Push failed: ";
        case JobKind::PUBLISH:
            return "Could not publish the branch: ";
        case JobKind::MARK_RESOLVED:
            return "Could not mark the file resolved: ";
        case JobKind::CONTINUE_OPERATION:
            return "Could not continue: ";
        case JobKind::ABORT_OPERATION:
            return "Could not abort: ";
        case JobKind::CLONE:
            return "Clone failed: ";
        case JobKind::CHECK_RECENT:
            return "";
        case JobKind::FIND_GIT:
        case JobKind::OPEN_REPO:
        case JobKind::REFRESH:
        case JobKind::LOAD_DIFF:
        case JobKind::LOAD_COMMIT:
        case JobKind::LOAD_COMMIT_DIFF:
        case JobKind::LOAD_LAST_COMMIT:
            return "";
    }
    return "";
}

static void apply_result(AppState& state, const JobResult& result)
{
    switch (result.kind)
    {
        case JobKind::FIND_GIT:
        {
            bool was_missing = state.is_git_checked && !state.is_git_found;
            state.is_git_checked = true;
            state.is_git_found = result.is_success;
            state.git_executable = result.git_executable;
            if (!result.is_success)
            {
                state.status_message = result.error;
                state.status_details.clear();
                return;
            }
            if (was_missing)
            {
                // Git works now (a new path in Settings): drop the error, reopen the repository
                state.status_message.clear();
                state.status_details.clear();
                if (!state.restore_repo.empty() && state.active_repo.empty())
                {
                    queue_open_repo(state, state.restore_repo,
                        "Last repository is no longer available.");
                }
            }
            return;
        }

        case JobKind::OPEN_REPO:
            if (result.is_success)
            {
                state.restore_repo.clear();
                apply_open_repo(state, result);
            }
            else if (state.is_git_found)
            {
                // With git working, a failed restore means the repository is really gone
                state.restore_repo.clear();
                state.status_message = result.error;
                state.status_details.clear();
            }
            // Without git every open fails; keep the message that says so, and keep
            // remembering the repository for the next launch
            return;

        case JobKind::CHECK_RECENT:
            if (result.paths == state.recent_repos)
            {
                state.recent_repo_problems = result.problems;
            }
            return;

        case JobKind::CLONE:
            if (result.is_success)
            {
                queue_open_repo(state, result.message, "The clone could not be opened.");
            }
            else if (result.is_cancelled)
            {
                state.status_message = "Clone cancelled. " + result.message +
                    " may be partly filled.";
                state.status_details.clear();
            }
            else
            {
                std::string explanation = git_explain_error(result.error);
                state.status_message = failure_prefix(result.kind) +
                    (explanation.empty() ? first_line(result.error) : explanation);
                state.status_details = result.error;
            }
            return;

        case JobKind::REFRESH:
        case JobKind::LOAD_DIFF:
        case JobKind::LOAD_COMMIT:
        case JobKind::LOAD_COMMIT_DIFF:
        case JobKind::LOAD_LAST_COMMIT:
        case JobKind::COMMIT:
        case JobKind::CHECKOUT_BRANCH:
        case JobKind::CREATE_BRANCH:
        case JobKind::DELETE_BRANCH:
        case JobKind::DISCARD:
        case JobKind::STASH:
        case JobKind::STASH_AND_CHECKOUT:
        case JobKind::STASH_POP:
        case JobKind::STASH_DROP:
        case JobKind::LOAD_STASH_DIFF:
        case JobKind::FETCH:
        case JobKind::PULL:
        case JobKind::PUSH:
        case JobKind::PUBLISH:
        case JobKind::MARK_RESOLVED:
        case JobKind::CONTINUE_OPERATION:
        case JobKind::ABORT_OPERATION:
            break;
    }

    // Everything below belongs to a repository; drop results from one we've left
    if (result.generation != state.repo_generation || result.repo_path != state.active_repo)
    {
        return;
    }

    if (result.kind == JobKind::LOAD_DIFF)
    {
        // Picked lines belong to one version of the diff: a file that changed since loses them
        auto selection = state.line_selections.find(result.diff_path);
        if (selection != state.line_selections.end() && result.is_success &&
            selection->second.diff_text != result.diff)
        {
            state.line_selections.erase(selection);
        }
        if (result.diff_path == state.selected_file_path)
        {
            set_diff(state.diff, result.is_success ? result.diff : "");
        }
        return;
    }

    if (result.kind == JobKind::LOAD_COMMIT)
    {
        if (result.commit_hash == state.selected_commit_hash)
        {
            state.commit_details = result.is_success ? result.commit_details : CommitDetails{};
        }
        return;
    }
    if (result.kind == JobKind::LOAD_STASH_DIFF)
    {
        if (result.diff_path == state.selected_stash_ref)
        {
            set_diff(state.stash_diff, result.is_success ? result.diff : "");
        }
        return;
    }
    if (result.kind == JobKind::LOAD_LAST_COMMIT)
    {
        if (result.is_success && state.is_amend)
        {
            set_commit_text(state, result.message);
            state.is_last_commit_pushed = result.is_pushed;
        }
        return;
    }
    if (result.kind == JobKind::LOAD_COMMIT_DIFF)
    {
        if (result.commit_hash == state.selected_commit_hash &&
            result.diff_path == state.selected_commit_file)
        {
            set_diff(state.commit_diff, result.is_success ? result.diff : "");
        }
        return;
    }

    if (result.has_snapshot)
    {
        apply_snapshot(state, result.snapshot);
    }
    if (result.kind == JobKind::REFRESH)
    {
        if (!result.is_success)
        {
            state.status_message = result.error;
            state.status_details.clear();
        }
        return;
    }

    if (result.is_cancelled)
    {
        state.status_message.clear();
        state.status_details.clear();
        return;
    }
    if (result.is_automatic)
    {
        // A background fetch only updates the counts: it neither reports a failure (offline,
        // no credentials) nor clears a message the user hasn't read
        if (!result.is_success)
        {
            LOG_WARN("automatic fetch failed: %s", result.error.c_str());
        }
        return;
    }

    if (result.is_success)
    {
        state.status_message.clear();
        state.status_details.clear();
        if (result.kind == JobKind::COMMIT || result.kind == JobKind::CONTINUE_OPERATION)
        {
            clear_commit_text(state);
            state.is_amend = false;
            state.is_last_commit_pushed = false;
        }
    }
    else
    {
        // Plain language when the failure is a known one, Git's text behind Details
        std::string explanation = git_explain_error(result.error);
        state.status_message = failure_prefix(result.kind) +
            (explanation.empty() ? first_line(result.error) : explanation);
        state.status_details = result.error;
    }
}

static void apply_results(AppState& state)
{
    JobResult result;
    while (jobs_pop_result(result))
    {
#ifdef SURUME_TOOLS
        char line[PROFILE_LINE_SIZE];
        snprintf(line, sizeof(line), "job %-28s %8.1f ms\n", result.label, result.duration_ms);
        profile_job_lines.push_back(line);
#endif
        apply_result(state, result);
    }

    state.is_busy = jobs_get_status(state.is_mutation_running, state.is_network_running,
        state.busy_label);
}

static void queue_repo_job(const AppState& state, const Request& request, JobKind kind)
{
    if (state.active_repo.empty())
    {
        return;
    }

    Job job = make_job(state, kind);
    job.text = request.text;
    job.text2 = request.text2;
    job.flag = request.flag;
    jobs_push(job);
}

static void queue_commit_details(const AppState& state)
{
    if (state.active_repo.empty() || state.selected_commit_hash.empty())
    {
        return;
    }
    Job job = make_job(state, JobKind::LOAD_COMMIT);
    job.text = state.selected_commit_hash;
    jobs_push(job);
}

static void queue_commit_diff(const AppState& state)
{
    for (const FileStatus& file : state.commit_details.files)
    {
        if (file.path == state.selected_commit_file)
        {
            Job job = make_job(state, JobKind::LOAD_COMMIT_DIFF);
            job.text = state.selected_commit_hash;
            job.file = file;
            jobs_push(job);
            return;
        }
    }
}

// Discard one file's changes, or every change when path is empty.
static void queue_discard(const AppState& state, const std::string& path)
{
    if (state.active_repo.empty())
    {
        return;
    }

    Job job = make_job(state, JobKind::DISCARD);
    for (const FileStatus& file : state.repo.files)
    {
        if (path.empty() || file.path == path)
        {
            job.files.push_back(file);
        }
    }
    if (!job.files.empty())
    {
        jobs_push(job);
    }
}

// Commit the ticked files: both sides of a rename, so the old path's removal is included.
static void queue_commit(const AppState& state)
{
    if (state.active_repo.empty())
    {
        return;
    }

    Job job = make_job(state, JobKind::COMMIT);
    job.text = state.commit_summary;
    job.text2 = state.commit_description;
    job.flag = state.is_amend;
    for (const FileStatus& file : state.repo.files)
    {
        if (state.unticked_paths.count(file.path) != 0)
        {
            continue;
        }

        // A partially ticked file goes in as a patch of its selected lines
        auto selection = state.line_selections.find(file.path);
        if (selection != state.line_selections.end())
        {
            std::vector<DiffLine> lines;
            int max_columns = 0;
            git_parse_diff_lines(selection->second.diff_text, lines, max_columns);
            std::string patch;
            if (git_build_partial_patch(selection->second.diff_text, lines,
                selection->second.is_excluded, patch))
            {
                job.patches.push_back(patch);
            }
            continue;
        }

        job.paths.push_back(file.path);
        if (!file.old_path.empty())
        {
            job.paths.push_back(file.old_path);
        }
    }
    jobs_push(job);
}

static void handle_request(AppState& state, const Request& request, Window& window,
    const std::string& app_data_dir)
{
    switch (request.kind)
    {
        case RequestKind::OPEN_REPO_DIALOG:
        {
            std::string folder;
            if (pick_folder(window.hwnd, L"Open Repository",
                state.settings.default_open_directory, folder))
            {
                queue_open_repo(state, folder, "Not a valid Git repository root.");
            }
            break;
        }

        case RequestKind::SWITCH_REPO:
            queue_open_repo(state, request.text,
                "Repository no longer available: " + request.text);
            break;

        case RequestKind::OPEN_IN_EXPLORER:
            open_in_explorer(state.active_repo);
            break;

        case RequestKind::OPEN_IN_TERMINAL:
            open_in_terminal(window.hwnd, state.active_repo);
            break;

        case RequestKind::REFRESH:
            queue_repo_job(state, request, JobKind::REFRESH);
            break;

        case RequestKind::LOAD_DIFF:
            queue_diff(state);
            break;

        case RequestKind::LOAD_COMMIT:
            queue_commit_details(state);
            break;

        case RequestKind::LOAD_COMMIT_DIFF:
            queue_commit_diff(state);
            break;

        case RequestKind::LOAD_LAST_COMMIT:
            queue_repo_job(state, request, JobKind::LOAD_LAST_COMMIT);
            break;

        case RequestKind::COMMIT:
            queue_commit(state);
            break;

        case RequestKind::CHECKOUT_BRANCH:
            queue_repo_job(state, request, JobKind::CHECKOUT_BRANCH);
            break;

        case RequestKind::CREATE_BRANCH:
            queue_repo_job(state, request, JobKind::CREATE_BRANCH);
            break;

        case RequestKind::DELETE_BRANCH:
            queue_repo_job(state, request, JobKind::DELETE_BRANCH);
            break;

        case RequestKind::DISCARD:
            queue_discard(state, request.text);
            break;

        case RequestKind::STASH:
            queue_repo_job(state, request, JobKind::STASH);
            break;

        case RequestKind::STASH_AND_CHECKOUT:
            queue_repo_job(state, request, JobKind::STASH_AND_CHECKOUT);
            break;

        case RequestKind::STASH_POP:
            queue_repo_job(state, request, JobKind::STASH_POP);
            break;

        case RequestKind::STASH_DROP:
            queue_repo_job(state, request, JobKind::STASH_DROP);
            break;

        case RequestKind::LOAD_STASH_DIFF:
        {
            Request stash_request = request;
            stash_request.text = state.selected_stash_ref;
            queue_repo_job(state, stash_request, JobKind::LOAD_STASH_DIFF);
            break;
        }

        case RequestKind::SHOW_IN_EXPLORER:
            show_in_explorer(state.active_repo + "\\" + request.text);
            break;

        case RequestKind::SAVE_SETTINGS:
            if (state.settings.theme != window.theme_setting)
            {
                window.theme_setting = state.settings.theme;
                window.theme = theme_from_settings(state.settings);
                window.has_pending_theme_change = true;
            }
            if (state.settings.git_path != applied_git_path)
            {
                applied_git_path = state.settings.git_path;
                Job find_git = make_job(state, JobKind::FIND_GIT);
                find_git.text = applied_git_path;
                jobs_push(find_git);
            }
            next_auto_fetch_tick = 0; // the interval may have changed: start it again
            if (!persistence_save(state, app_data_dir))
            {
                state.status_message = "Could not save settings to " + app_data_dir;
                state.status_details.clear();
            }
            break;

        case RequestKind::FETCH:
            queue_repo_job(state, request, JobKind::FETCH);
            break;

        case RequestKind::PULL:
            queue_repo_job(state, request, JobKind::PULL);
            break;

        case RequestKind::PUSH:
            queue_repo_job(state, request, JobKind::PUSH);
            break;

        case RequestKind::PUBLISH:
            queue_repo_job(state, request, JobKind::PUBLISH);
            break;

        case RequestKind::CANCEL_SYNC:
            jobs_cancel_network();
            break;

        case RequestKind::OPEN_IN_EDITOR:
            open_in_editor(state, request.text.empty() ? state.active_repo :
                state.active_repo + "\\" + request.text);
            break;

        case RequestKind::MARK_RESOLVED:
        {
            Job job = make_job(state, JobKind::MARK_RESOLVED);
            job.paths.push_back(request.text);
            jobs_push(job);
            break;
        }

        case RequestKind::CONTINUE_OPERATION:
            queue_repo_job(state, request, JobKind::CONTINUE_OPERATION);
            break;

        case RequestKind::ABORT_OPERATION:
            queue_repo_job(state, request, JobKind::ABORT_OPERATION);
            break;

        case RequestKind::PICK_CLONE_FOLDER:
        {
            std::string folder;
            if (pick_folder(window.hwnd, L"Clone Into", request.text, folder))
            {
                state.picked_clone_folder = folder;
            }
            break;
        }

        case RequestKind::CLONE:
        {
            Job job = make_job(state, JobKind::CLONE);
            job.repo_path.clear();
            job.text = request.text;
            job.text2 = request.text2;
            jobs_push(job);
            break;
        }

        case RequestKind::REMOVE_RECENT_REPO:
        {
            auto position = std::find(state.recent_repos.begin(), state.recent_repos.end(),
                request.text);
            if (position == state.recent_repos.end())
            {
                break;
            }
            size_t index = position - state.recent_repos.begin();
            state.recent_repos.erase(position);
            if (index < state.recent_repo_problems.size())
            {
                state.recent_repo_problems.erase(state.recent_repo_problems.begin() + index);
            }
            if (!persistence_save(state, app_data_dir))
            {
                state.status_message = "Could not save the recent list to " + app_data_dir;
                state.status_details.clear();
            }
            break;
        }

        case RequestKind::EXIT:
            window.is_quit_requested = true;
            break;
    }
}

// Queue a background fetch when auto-fetch is on and the interval has passed. The first one
// comes one interval after opening a repository or changing the setting.
static void handle_auto_fetch(AppState& state)
{
    bool is_enabled = state.settings.is_auto_fetch_enabled && state.is_git_found &&
        !state.active_repo.empty();
    if (!is_enabled)
    {
        next_auto_fetch_tick = 0;
        return;
    }

    ULONGLONG now = GetTickCount64();
    ULONGLONG interval = (ULONGLONG)state.settings.auto_fetch_interval_minutes *
        MILLISECONDS_PER_MINUTE;
    if (next_auto_fetch_tick == 0 || auto_fetch_generation != state.repo_generation)
    {
        next_auto_fetch_tick = now + interval;
        auto_fetch_generation = state.repo_generation;
        return;
    }
    if (now < next_auto_fetch_tick)
    {
        return;
    }

    next_auto_fetch_tick = now + interval;
    std::string remote;
    std::string upstream_branch;
    if (state.is_mutation_running || !git_pick_remote(state.repo, remote, upstream_branch))
    {
        return; // try again next interval
    }
    LOG_INFO("auto-fetch from %s", remote.c_str());
    Job job = make_job(state, JobKind::FETCH);
    job.text = remote;
    job.flag = true;
    jobs_push(job);
}

// Block until there is input, a job result, or a reason to draw, so an idle window costs
// nothing. active_frames counts down the frames still to draw after the last event. An
// automatic fetch that is due wakes the loop too.
static void wait_for_events(int& active_frames)
{
    DWORD timeout = INFINITE;
    if (next_auto_fetch_tick != 0)
    {
        ULONGLONG now = GetTickCount64();
        timeout = now >= next_auto_fetch_tick ? 0 : (DWORD)(next_auto_fetch_tick - now);
    }
    if (main_window.is_occluded)
    {
        timeout = std::min(timeout, OCCLUDED_POLL_MILLISECONDS);
    }
    else if (active_frames > 0)
    {
        timeout = 0;
    }
    else if (ImGui::GetIO().WantTextInput)
    {
        timeout = std::min(timeout, CURSOR_BLINK_MILLISECONDS);
    }
    else if (ImGui::IsAnyItemHovered())
    {
        timeout = std::min(timeout, HOVER_POLL_MILLISECONDS);
    }

    HANDLE wake = (HANDLE)jobs_wake_event();
    DWORD wait = MsgWaitForMultipleObjectsEx(1, &wake, timeout, QS_ALLINPUT,
        MWMO_INPUTAVAILABLE);
    if (wait == WAIT_OBJECT_0 || wait == WAIT_OBJECT_0 + 1)
    {
        active_frames = ACTIVE_FRAMES;
    }
}

// Handle the requests the GUI made this frame. Runs after present so a dialog doesn't stall a
// half-drawn frame.
static void handle_requests(AppState& state, Window& window, const std::string& app_data_dir)
{
    std::vector<Request> requests;
    requests.swap(state.requests);
    for (const Request& request : requests)
    {
        handle_request(state, request, window, app_data_dir);
    }
}

#ifdef SURUME_TOOLS
// Read the tool options (see DebugOptions) from the command line. Unknown arguments are
// ignored.
static void parse_debug_options(DebugOptions& options)
{
    int count = 0;
    wchar_t** args = CommandLineToArgvW(GetCommandLineW(), &count);
    if (args == nullptr)
    {
        return;
    }

    for (int i = 1; i + 1 < count; i++)
    {
        if (wcscmp(args[i], L"--screenshot") == 0)
        {
            options.screenshot_path = to_utf8(args[i + 1]);
        }
        else if (wcscmp(args[i], L"--theme") == 0)
        {
            options.theme = to_utf8(args[i + 1]);
        }
        else if (wcscmp(args[i], L"--select") == 0)
        {
            options.select_path = to_utf8(args[i + 1]);
        }
        else if (wcscmp(args[i], L"--profile") == 0)
        {
            options.profile_path = to_utf8(args[i + 1]);
        }
        else if (wcscmp(args[i], L"--drive") == 0)
        {
            options.drive_path = to_utf8(args[i + 1]);
        }
        else if (wcscmp(args[i], L"--report") == 0)
        {
            options.report_path = to_utf8(args[i + 1]);
        }
        else if (wcscmp(args[i], L"--data") == 0)
        {
            options.data_dir = to_utf8(args[i + 1]);
            if (!options.data_dir.empty() && options.data_dir.back() != '\\')
            {
                options.data_dir += '\\';
            }
        }
    }
    LocalFree(args);
}

// Copy the back buffer (RGBA) to a 32-bit top-down BMP. Call after render, before present.
// Returns false if the copy or the file fails.
static bool save_screenshot(const Window& window, const std::string& path)
{
    ID3D11Texture2D* back_buffer = nullptr;
    HRESULT hr = window.swap_chain->GetBuffer(0, IID_PPV_ARGS(&back_buffer));
    if (FAILED(hr) || back_buffer == nullptr)
    {
        LOG_ERROR("screenshot: GetBuffer failed: HRESULT 0x%08X", (unsigned)hr);
        return false;
    }

    D3D11_TEXTURE2D_DESC description;
    back_buffer->GetDesc(&description);
    description.Usage = D3D11_USAGE_STAGING;
    description.BindFlags = 0;
    description.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    description.MiscFlags = 0;
    ID3D11Texture2D* staging = nullptr;
    hr = window.device->CreateTexture2D(&description, nullptr, &staging);
    if (FAILED(hr) || staging == nullptr)
    {
        LOG_ERROR("screenshot: CreateTexture2D failed: HRESULT 0x%08X", (unsigned)hr);
        back_buffer->Release();
        return false;
    }
    window.device_context->CopyResource(staging, back_buffer);
    back_buffer->Release();

    D3D11_MAPPED_SUBRESOURCE mapped;
    hr = window.device_context->Map(staging, 0, D3D11_MAP_READ, 0, &mapped);
    if (FAILED(hr))
    {
        LOG_ERROR("screenshot: Map failed: HRESULT 0x%08X", (unsigned)hr);
        staging->Release();
        return false;
    }

    int width = (int)description.Width;
    int height = (int)description.Height;
    std::vector<unsigned char> pixels((size_t)width * height * 4);
    for (int y = 0; y < height; y++)
    {
        const unsigned char* source =
            (const unsigned char*)mapped.pData + (size_t)y * mapped.RowPitch;
        unsigned char* destination = pixels.data() + (size_t)y * width * 4;
        for (int x = 0; x < width; x++)
        {
            destination[x * 4 + 0] = source[x * 4 + 2]; // BMP is BGRA
            destination[x * 4 + 1] = source[x * 4 + 1];
            destination[x * 4 + 2] = source[x * 4 + 0];
            destination[x * 4 + 3] = 255;
        }
    }
    window.device_context->Unmap(staging, 0);
    staging->Release();

    BITMAPINFOHEADER info = {};
    info.biSize = sizeof(info);
    info.biWidth = width;
    info.biHeight = -height; // top-down rows
    info.biPlanes = 1;
    info.biBitCount = BMP_BITS_PER_PIXEL;
    info.biCompression = BI_RGB;
    BITMAPFILEHEADER header = {};
    header.bfType = BMP_SIGNATURE;
    header.bfOffBits = sizeof(header) + sizeof(info);
    header.bfSize = header.bfOffBits + (DWORD)pixels.size();

    FILE* file = nullptr;
    if (_wfopen_s(&file, to_wide(path).data(), L"wb") != 0 || file == nullptr)
    {
        LOG_ERROR("screenshot: could not open '%s'", path.c_str());
        return false;
    }
    bool is_written = fwrite(&header, sizeof(header), 1, file) == 1 &&
        fwrite(&info, sizeof(info), 1, file) == 1 &&
        fwrite(pixels.data(), 1, pixels.size(), file) == pixels.size();
    fclose(file);
    LOG_INFO("screenshot: %s '%s' (%dx%d)", is_written ? "saved" : "failed to write",
        path.c_str(), width, height);
    return is_written;
}
#endif

#ifdef SURUME_TOOLS
static double private_megabytes()
{
    PROCESS_MEMORY_COUNTERS_EX memory = {};
    memory.cb = sizeof(memory);
    K32GetProcessMemoryInfo(GetCurrentProcess(), (PROCESS_MEMORY_COUNTERS*)&memory,
        sizeof(memory));
    return (double)memory.PrivateUsage / BYTES_PER_MB;
}

static double profile_now(const Profile& profile)
{
    LARGE_INTEGER now;
    QueryPerformanceCounter(&now);
    return (double)(now.QuadPart - profile.start.QuadPart) * 1000.0 /
        (double)profile.frequency.QuadPart;
}

// Write the --profile report. Returns false if the file can't be written.
static bool write_profile(const Profile& profile, const AppState& state,
    const std::string& path)
{
    std::vector<double> sorted = profile.frame_times;
    std::sort(sorted.begin(), sorted.end());
    double total = 0.0;
    for (double time : sorted)
    {
        total += time;
    }
    size_t count = sorted.size();
    double average = count > 0 ? total / (double)count : 0.0;
    double median = count > 0 ? sorted[count / 2] : 0.0;
    double p99 = count > 0 ? sorted[std::min(count - 1, count * 99 / 100)] : 0.0;
    double worst = count > 0 ? sorted.back() : 0.0;

    PROCESS_MEMORY_COUNTERS_EX memory = {};
    memory.cb = sizeof(memory);
    K32GetProcessMemoryInfo(GetCurrentProcess(), (PROCESS_MEMORY_COUNTERS*)&memory,
        sizeof(memory));

    FILE* file = nullptr;
    if (_wfopen_s(&file, to_wide(path).data(), L"w") != 0 || file == nullptr)
    {
        return false;
    }
    fprintf(file, "repository        %s\n", state.active_repo.c_str());
    fprintf(file, "changed files     %d\n", (int)state.repo.files.size());
    fprintf(file, "branches          %d\n", (int)state.repo.branches.size());
    fprintf(file, "commits listed    %d\n", (int)state.repo.commits.size());
    fprintf(file, "diff lines        %d (%.1f MB)\n", (int)state.diff.lines.size(),
        (double)state.diff.text.size() / BYTES_PER_MB);
    fprintf(file, "first frame       %.1f ms\n", profile.first_frame);
    fprintf(file, "repository loaded %.1f ms\n", profile.repo_loaded);
    fprintf(file, "diff loaded       %.1f ms\n", profile.diff_loaded);
    fprintf(file, "frames timed      %d\n", (int)count);
    fprintf(file, "frame cpu avg     %.3f ms\n", average);
    fprintf(file, "frame cpu median  %.3f ms\n", median);
    fprintf(file, "frame cpu p99     %.3f ms\n", p99);
    fprintf(file, "frame cpu worst   %.3f ms\n", worst);
    fprintf(file, "peak working set  %.1f MB\n", (double)memory.PeakWorkingSetSize / BYTES_PER_MB);
    fprintf(file, "working set now   %.1f MB\n", (double)memory.WorkingSetSize / BYTES_PER_MB);
    fprintf(file, "private bytes     %.1f MB\n", (double)memory.PrivateUsage / BYTES_PER_MB);
    fprintf(file, "private at start  %.1f MB\n", profile.private_at_start);
    fprintf(file, "after window      %.1f MB\n", profile.private_after_window);
    fprintf(file, "after first frame %.1f MB\n", profile.private_after_first_frame);
    for (const std::string& line : profile_job_lines)
    {
        fputs(line.c_str(), file);
    }
    fclose(file);
    return true;
}
#endif

int WINAPI WinMain(HINSTANCE, HINSTANCE, LPSTR, int)
{
#ifdef SURUME_TOOLS
    Profile profile;
    QueryPerformanceFrequency(&profile.frequency);
    QueryPerformanceCounter(&profile.start);
    profile.private_at_start = private_megabytes();
#endif
    ImGui_ImplWin32_EnableDpiAwareness();
    std::string app_data_dir = get_app_data_dir();
#ifdef SURUME_TOOLS
    DebugOptions debug_options;
    parse_debug_options(debug_options);
    if (!debug_options.data_dir.empty())
    {
        app_data_dir = debug_options.data_dir;
        CreateDirectoryW(to_wide(app_data_dir).data(), nullptr);
    }
    bool is_drive_run = !debug_options.drive_path.empty();
    if (is_drive_run)
    {
        // An assert must end a scripted run, not wait on a dialog nobody will see
        _set_error_mode(_OUT_TO_STDERR);
        _set_abort_behavior(0, _WRITE_ABORT_MSG | _CALL_REPORTFAULT);
    }
#endif
    log_init(app_data_dir);
    LOG_INFO("=== Surume starting === app data '%s'", app_data_dir.c_str());

    AppState state;
    persistence_load(state, app_data_dir);
    main_window.theme = theme_from_settings(state.settings);
    main_window.theme_setting = state.settings.theme;
#ifdef SURUME_TOOLS
    if (!debug_options.theme.empty() && !theme_from_key(debug_options.theme, main_window.theme))
    {
        LOG_WARN("--theme: unknown theme '%s'", debug_options.theme.c_str());
    }
    bool is_screenshot_run = !debug_options.screenshot_path.empty();
    bool is_profile_run = !debug_options.profile_path.empty();
    profile.is_diff_wanted = !debug_options.select_path.empty();
#endif
    if (!window_init(main_window, L"Surume"))
    {
        LOG_ERROR("window_init failed, aborting");
        log_shutdown();
        return 1;
    }
#ifdef SURUME_TOOLS
    profile.private_after_window = private_megabytes();
    if (is_drive_run)
    {
        std::string report = debug_options.report_path.empty() ?
            debug_options.drive_path + ".report.txt" : debug_options.report_path;
        if (!driver_start(debug_options.drive_path, report))
        {
            LOG_ERROR("--drive: could not read '%s'", debug_options.drive_path.c_str());
            is_drive_run = false;
        }
    }
#endif
    if (!jobs_start())
    {
        LOG_ERROR("jobs_start failed, aborting");
        window_shutdown(main_window);
        log_shutdown();
        return 1;
    }

    app_init(state);
    check_recent_repos(state);

    int frame_count = 0;
    int active_frames = ACTIVE_FRAMES;
    while (true)
    {
#ifdef SURUME_TOOLS
        if (is_screenshot_run || is_profile_run || is_drive_run)
        {
            active_frames = ACTIVE_FRAMES; // keep drawing, even while occluded
            main_window.is_occluded = false;
        }
#endif
        wait_for_events(active_frames);
        pump_messages(main_window);
        if (main_window.is_quit_requested)
        {
            break;
        }
        if (is_still_occluded(main_window))
        {
            active_frames = 0; // nothing to draw: sleep until input or the next poll
            continue;
        }

        if (main_window.was_activated)
        {
            // Files may have changed in an editor or terminal while we were in the background
            main_window.was_activated = false;
            push_request(state, RequestKind::REFRESH);
            check_recent_repos(state);
        }
        apply_results(state);
        handle_auto_fetch(state);
#ifdef SURUME_TOOLS
        if (!debug_options.select_path.empty() && !state.repo.files.empty())
        {
            state.selected_file_path = debug_options.select_path;
            debug_options.select_path.clear();
            push_request(state, RequestKind::LOAD_DIFF);
        }
#endif
        handle_dpi_change(main_window);
        handle_theme_change(main_window);
        handle_resize(main_window);
        if (main_window.is_device_lost && !recreate_device(main_window))
        {
            Sleep(DEVICE_RETRY_MILLISECONDS); // the GPU isn't back yet
            continue;
        }
        begin_frame(state);
        state.title_bar.icon_texture = main_window.icon_texture;
        state.title_bar.is_maximized = IsZoomed(main_window.hwnd) != 0;
        state.title_bar.hovered = main_window.hovered_button;
#ifdef SURUME_TOOLS
        double frame_start = profile_now(profile);
#endif
        gui_render(state);
        main_window.title_bar = state.title_bar;
        render(main_window);
#ifdef SURUME_TOOLS
        if (is_profile_run)
        {
            double now = profile_now(profile);
            if (profile.first_frame == 0.0)
            {
                profile.first_frame = now;
                profile.private_after_first_frame = private_megabytes();
            }
            if (profile.repo_loaded == 0.0 && !state.active_repo.empty())
            {
                profile.repo_loaded = now;
            }
            if (profile.diff_loaded == 0.0 && !state.diff.text.empty())
            {
                profile.diff_loaded = now;
                state.diff.is_large_confirmed = true; // time drawing the diff, not the notice
            }
            bool is_loaded = profile.repo_loaded > 0.0 && !state.is_busy &&
                (!profile.is_diff_wanted || profile.diff_loaded > 0.0);
            if (is_loaded)
            {
                profile.frame_times.push_back(now - frame_start);
            }
            bool is_done = (int)profile.frame_times.size() >= PROFILE_FRAMES ||
                now > PROFILE_TIMEOUT_MS;
            if (is_done)
            {
                if (is_screenshot_run)
                {
                    save_screenshot(main_window, debug_options.screenshot_path);
                }
                write_profile(profile, state, debug_options.profile_path);
                main_window.is_quit_requested = true;
            }
        }
        else if (is_screenshot_run && frame_count + 1 >= SCREENSHOT_FRAMES)
        {
            save_screenshot(main_window, debug_options.screenshot_path);
            main_window.is_quit_requested = true;
        }
        if (is_drive_run)
        {
            std::string shot = driver_take_screenshot_path();
            if (!shot.empty())
            {
                save_screenshot(main_window, shot);
            }
            if (driver_is_finished())
            {
                main_window.is_quit_requested = true;
            }
        }
#endif
        present(main_window);
        handle_requests(state, main_window, app_data_dir);

        ++frame_count;
        if (active_frames > 0)
        {
            --active_frames;
        }
        if (frame_count % HEARTBEAT_FRAMES == 0)
        {
            LOG_DEBUG("heartbeat: frame %d", frame_count);
        }
    }

#ifdef SURUME_TOOLS
    driver_on_quit();
#endif
    jobs_stop();
    if (!persistence_save(state, app_data_dir))
    {
        LOG_ERROR("persistence_save failed; settings or recent repos were not saved");
    }
    window_shutdown(main_window);

    LOG_INFO("=== Surume exiting cleanly after %d frames ===", frame_count);
    log_shutdown();
    return 0;
}
