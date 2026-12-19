#ifdef _WIN32

#ifndef NOMINMAX
#define NOMINMAX
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#include <mmsystem.h>
#include <xinput.h>

#include <algorithm>
#include <array>
#include <cstdio>
#include <deque>
#include <new>

#include "common/log.h"
#include "frontend/win32_frontend.h"

#ifdef _MSC_VER
#pragma comment(lib, "winmm.lib")
#pragma comment(lib, "xinput.lib")
#endif

namespace psx {

struct Win32AudioState {
    static constexpr size_t kFramesPerBuffer = 1024;
    static constexpr size_t kPendingLimit = 8192;

    struct Buffer {
        WAVEHDR header{};
        std::array<s16, kFramesPerBuffer * 2> samples{};
        bool prepared = false;
    };

    HWAVEOUT output = nullptr;
    std::array<Buffer, 4> buffers{};
    std::deque<s16> pending;

    bool open() {
        WAVEFORMATEX format{};
        format.wFormatTag = WAVE_FORMAT_PCM;
        format.nChannels = 2;
        format.nSamplesPerSec = 44100;
        format.wBitsPerSample = 16;
        format.nBlockAlign = 4;
        format.nAvgBytesPerSec = format.nSamplesPerSec * format.nBlockAlign;
        return waveOutOpen(&output, WAVE_MAPPER, &format, 0, 0, CALLBACK_NULL) == MMSYSERR_NOERROR;
    }

    void queue(const std::vector<s16>& samples) {
        for (s16 sample : samples) pending.push_back(sample);
        while (pending.size() > kPendingLimit) {
            pending.pop_front();
            if (!pending.empty()) pending.pop_front();
        }
        pump();
    }

    void pump() {
        if (!output) return;
        for (Buffer& buffer : buffers) {
            if (buffer.prepared) {
                if (!(buffer.header.dwFlags & WHDR_DONE)) continue;
                waveOutUnprepareHeader(output, &buffer.header, sizeof(buffer.header));
                buffer.prepared = false;
            }
            const size_t frames = std::min(kFramesPerBuffer, pending.size() / 2);
            if (!frames) continue;
            for (size_t i = 0; i < frames * 2; ++i) {
                buffer.samples[i] = pending.front();
                pending.pop_front();
            }
            buffer.header = {};
            buffer.header.lpData = reinterpret_cast<LPSTR>(buffer.samples.data());
            buffer.header.dwBufferLength = static_cast<DWORD>(frames * 2 * sizeof(s16));
            if (waveOutPrepareHeader(output, &buffer.header, sizeof(buffer.header)) != MMSYSERR_NOERROR)
                continue;
            buffer.prepared = true;
            if (waveOutWrite(output, &buffer.header, sizeof(buffer.header)) != MMSYSERR_NOERROR) {
                waveOutUnprepareHeader(output, &buffer.header, sizeof(buffer.header));
                buffer.prepared = false;
            }
        }
    }

    ~Win32AudioState() {
        if (!output) return;
        waveOutReset(output);
        for (Buffer& buffer : buffers)
            if (buffer.prepared) waveOutUnprepareHeader(output, &buffer.header, sizeof(buffer.header));
        waveOutClose(output);
    }
};

namespace {

const char* const kClassName = "ps1emuWindow";

inline unsigned bit(PadButton b) { return 1u << static_cast<unsigned>(b); }

LRESULT CALLBACK wnd_proc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    auto* self = reinterpret_cast<Win32Frontend*>(GetWindowLongPtrA(hwnd, GWLP_USERDATA));
    switch (msg) {
    case WM_NCCREATE: {
        const auto* cs = reinterpret_cast<const CREATESTRUCTA*>(lp);
        SetWindowLongPtrA(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(cs->lpCreateParams));
        break;
    }
    case WM_KEYDOWN:
        if (self && !(lp & (1 << 30))) self->on_key(static_cast<unsigned>(wp), true);
        return 0;
    case WM_KEYUP:
        if (self) self->on_key(static_cast<unsigned>(wp), false);
        return 0;
    case WM_KILLFOCUS:
        if (self) self->on_focus_lost();
        break;
    case WM_ERASEBKGND: return 1;
    case WM_CLOSE:
        if (self) self->on_close();
        return 0;
    default: break;
    }
    return DefWindowProcA(hwnd, msg, wp, lp);
}

bool map_key(unsigned vk, PadButton& out) {
    switch (vk) {
    case VK_UP: out = PadButton::Up; return true;
    case VK_DOWN: out = PadButton::Down; return true;
    case VK_LEFT: out = PadButton::Left; return true;
    case VK_RIGHT: out = PadButton::Right; return true;
    case 'X': out = PadButton::Cross; return true;
    case 'Z': out = PadButton::Circle; return true;
    case 'S': out = PadButton::Triangle; return true;
    case 'A': out = PadButton::Square; return true;
    case 'Q': out = PadButton::L1; return true;
    case 'W': out = PadButton::R1; return true;
    case '1': out = PadButton::L2; return true;
    case '2': out = PadButton::R2; return true;
    case VK_RETURN: out = PadButton::Start; return true;
    case VK_BACK: out = PadButton::Select; return true;
    default: return false;
    }
}

}

Win32Frontend::~Win32Frontend() {
    delete audio_;
    if (hwnd_) DestroyWindow(static_cast<HWND>(hwnd_));
}

bool Win32Frontend::init(const char* title, int width, int height) {
    HINSTANCE inst = GetModuleHandleA(nullptr);
    WNDCLASSEXA wc = {};
    wc.cbSize = sizeof(wc);
    wc.style = CS_HREDRAW | CS_VREDRAW;
    wc.lpfnWndProc = wnd_proc;
    wc.hInstance = inst;
    wc.hCursor = LoadCursorA(nullptr, MAKEINTRESOURCEA(32512));
    wc.lpszClassName = kClassName;
    if (!RegisterClassExA(&wc) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) return false;

    RECT r = {0, 0, width, height};
    AdjustWindowRect(&r, WS_OVERLAPPEDWINDOW, FALSE);
    HWND hwnd = CreateWindowExA(0, kClassName, title, WS_OVERLAPPEDWINDOW | WS_VISIBLE, CW_USEDEFAULT,
                                CW_USEDEFAULT, r.right - r.left, r.bottom - r.top, nullptr, nullptr, inst, this);
    hwnd_ = hwnd;
    if (hwnd) {
        auto* audio = new (std::nothrow) Win32AudioState();
        if (audio && audio->open()) {
            audio_ = audio;
        } else {
            PSX_LOG(Warn, "could not open 44.1 kHz stereo audio output");
            delete audio;
        }
    }
    return hwnd != nullptr;
}

void Win32Frontend::queue_audio(const std::vector<s16>& samples) {
    if (audio_) audio_->queue(samples);
}

void Win32Frontend::set_title(const char* title) {
    if (hwnd_) SetWindowTextA(static_cast<HWND>(hwnd_), title);
}

bool Win32Frontend::poll(Pad& pad) {
    MSG msg;
    while (PeekMessageA(&msg, nullptr, 0, 0, PM_REMOVE)) {
        if (msg.message == WM_QUIT) quit_ = true;
        TranslateMessage(&msg);
        DispatchMessageA(&msg);
    }
    pad.set_pressed_mask(static_cast<u16>(kb_mask_ | poll_winmm() | poll_xinput()));
    return !quit_;
}

void Win32Frontend::on_key(unsigned vk, bool down) {
    if (vk == VK_ESCAPE && down) {
        quit_ = true;
        return;
    }
    if (vk == VK_F12 && down) screenshot_ = true;
    if (vk == VK_F11 && down) vram_dump_ = true;
    if (vk == VK_TAB) {
        fast_forward_ = down;
        return;
    }
    PadButton b;
    if (map_key(vk, b)) {
        if (down) kb_mask_ |= bit(b);
        else kb_mask_ &= ~bit(b);
    }
}

void Win32Frontend::on_focus_lost() {
    fast_forward_ = false;
    kb_mask_ = 0;
}

unsigned Win32Frontend::poll_winmm() {
    JOYINFOEX ji = {};
    ji.dwSize = sizeof(ji);
    ji.dwFlags = JOY_RETURNALL;

    if (joy_id_ < 0) {
        if (joy_scan_++ % 60 != 0) return 0;
        const UINT n = std::min<UINT>(joyGetNumDevs(), 16);
        for (UINT id = 0; id < n; ++id) {
            if (joyGetPosEx(id, &ji) != JOYERR_NOERROR) continue;
            joy_id_ = static_cast<int>(id);
            JOYCAPSA caps = {};
            joyGetDevCapsA(id, &caps, sizeof(caps));
            std::printf("Controller connected: %s\n", caps.szPname);
            break;
        }
        if (joy_id_ < 0) return 0;
    }
    if (joyGetPosEx(static_cast<UINT>(joy_id_), &ji) != JOYERR_NOERROR) {
        joy_id_ = -1;
        std::printf("Controller disconnected\n");
        return 0;
    }

    static DWORD last_buttons = 0, last_pov = 0;
    if (ji.dwButtons != last_buttons || ji.dwPOV != last_pov) {
        PSX_LOG(Info, "joystick buttons=%08x pov=%u x=%u y=%u", static_cast<unsigned>(ji.dwButtons),
                static_cast<unsigned>(ji.dwPOV), static_cast<unsigned>(ji.dwXpos), static_cast<unsigned>(ji.dwYpos));
        last_buttons = ji.dwButtons;
        last_pov = ji.dwPOV;
    }

    unsigned m = 0;
    const DWORD b = ji.dwButtons;
    if (b & (1u << 0)) m |= bit(PadButton::Square);
    if (b & (1u << 1)) m |= bit(PadButton::Cross);
    if (b & (1u << 2)) m |= bit(PadButton::Circle);
    if (b & (1u << 3)) m |= bit(PadButton::Triangle);
    if (b & (1u << 4)) m |= bit(PadButton::L1);
    if (b & (1u << 5)) m |= bit(PadButton::R1);
    if (b & (1u << 6)) m |= bit(PadButton::L2);
    if (b & (1u << 7)) m |= bit(PadButton::R2);
    if (b & (1u << 8)) m |= bit(PadButton::Select);
    if (b & (1u << 9)) m |= bit(PadButton::Start);

    const DWORD pov = ji.dwPOV;
    if (pov < 36000) {
        if (pov >= 31500 || pov <= 4500) m |= bit(PadButton::Up);
        if (pov >= 4500 && pov <= 13500) m |= bit(PadButton::Right);
        if (pov >= 13500 && pov <= 22500) m |= bit(PadButton::Down);
        if (pov >= 22500 && pov <= 31500) m |= bit(PadButton::Left);
    }
    if (ji.dwXpos < 16384) m |= bit(PadButton::Left);
    if (ji.dwXpos > 49152) m |= bit(PadButton::Right);
    if (ji.dwYpos < 16384) m |= bit(PadButton::Up);
    if (ji.dwYpos > 49152) m |= bit(PadButton::Down);
    return m;
}

unsigned Win32Frontend::poll_xinput() {
    if (!xinput_up_ && xinput_scan_++ % 120 != 0) return 0;
    XINPUT_STATE st = {};
    if (XInputGetState(0, &st) != ERROR_SUCCESS) {
        if (xinput_up_) std::printf("XInput controller disconnected\n");
        xinput_up_ = false;
        return 0;
    }
    if (!xinput_up_) {
        xinput_up_ = true;
        std::printf("XInput controller connected\n");
    }
    const XINPUT_GAMEPAD& g = st.Gamepad;
    unsigned m = 0;
    if (g.wButtons & XINPUT_GAMEPAD_A) m |= bit(PadButton::Cross);
    if (g.wButtons & XINPUT_GAMEPAD_B) m |= bit(PadButton::Circle);
    if (g.wButtons & XINPUT_GAMEPAD_X) m |= bit(PadButton::Square);
    if (g.wButtons & XINPUT_GAMEPAD_Y) m |= bit(PadButton::Triangle);
    if (g.wButtons & XINPUT_GAMEPAD_LEFT_SHOULDER) m |= bit(PadButton::L1);
    if (g.wButtons & XINPUT_GAMEPAD_RIGHT_SHOULDER) m |= bit(PadButton::R1);
    if (g.bLeftTrigger > 128) m |= bit(PadButton::L2);
    if (g.bRightTrigger > 128) m |= bit(PadButton::R2);
    if (g.wButtons & XINPUT_GAMEPAD_BACK) m |= bit(PadButton::Select);
    if (g.wButtons & XINPUT_GAMEPAD_START) m |= bit(PadButton::Start);
    if (g.wButtons & XINPUT_GAMEPAD_DPAD_UP) m |= bit(PadButton::Up);
    if (g.wButtons & XINPUT_GAMEPAD_DPAD_DOWN) m |= bit(PadButton::Down);
    if (g.wButtons & XINPUT_GAMEPAD_DPAD_LEFT) m |= bit(PadButton::Left);
    if (g.wButtons & XINPUT_GAMEPAD_DPAD_RIGHT) m |= bit(PadButton::Right);
    if (g.sThumbLX < -16000) m |= bit(PadButton::Left);
    if (g.sThumbLX > 16000) m |= bit(PadButton::Right);
    if (g.sThumbLY > 16000) m |= bit(PadButton::Up);
    if (g.sThumbLY < -16000) m |= bit(PadButton::Down);
    return m;
}

void Win32Frontend::present(const Gpu::Frame& f) {
    if (!hwnd_ || f.pixels.empty()) return;
    HWND hwnd = static_cast<HWND>(hwnd_);
    HDC dc = GetDC(hwnd);
    RECT rc;
    GetClientRect(hwnd, &rc);
    const int cw = rc.right - rc.left, ch = rc.bottom - rc.top;
    if (cw <= 0 || ch <= 0) {
        ReleaseDC(hwnd, dc);
        return;
    }

    int dw = cw, dh = cw * 3 / 4;
    if (dh > ch) {
        dh = ch;
        dw = ch * 4 / 3;
    }
    const int dx = (cw - dw) / 2, dy = (ch - dh) / 2;

    HBRUSH black = static_cast<HBRUSH>(GetStockObject(BLACK_BRUSH));
    const RECT bars[4] = {{0, 0, dx, ch}, {dx + dw, 0, cw, ch}, {dx, 0, dx + dw, dy}, {dx, dy + dh, dx + dw, ch}};
    for (const RECT& b : bars)
        if (b.right > b.left && b.bottom > b.top) FillRect(dc, &b, black);

    BITMAPINFO bi = {};
    bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bi.bmiHeader.biWidth = f.width;
    bi.bmiHeader.biHeight = -f.height;
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    bi.bmiHeader.biCompression = BI_RGB;
    SetStretchBltMode(dc, COLORONCOLOR);
    StretchDIBits(dc, dx, dy, dw, dh, 0, 0, f.width, f.height, f.pixels.data(), &bi, DIB_RGB_COLORS, SRCCOPY);
    ReleaseDC(hwnd, dc);
}

}

#endif
