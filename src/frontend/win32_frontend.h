#pragma once
#include <vector>

#include "gpu/gpu.h"
#include "input/pad.h"

namespace psx {

struct Win32AudioState;

class Win32Frontend {
public:
    ~Win32Frontend();
    bool init(const char* title, int width, int height);

    bool poll(Pad& pad);
    void present(const Gpu::Frame& frame);
    void queue_audio(const std::vector<s16>& samples);
    bool fast_forward() const { return fast_forward_; }
    void set_title(const char* title);
    bool take_screenshot() { return take(screenshot_); }
    bool take_vram_dump() { return take(vram_dump_); }

    void on_key(unsigned virtual_key, bool down);
    void on_close() { quit_ = true; }
    void on_focus_lost();

private:
    static bool take(bool& flag) {
        const bool v = flag;
        flag = false;
        return v;
    }
    unsigned poll_winmm();
    unsigned poll_xinput();

    void* hwnd_ = nullptr;
    bool quit_ = false;
    bool fast_forward_ = false;
    bool screenshot_ = false, vram_dump_ = false;
    unsigned kb_mask_ = 0;
    int joy_id_ = -1;
    unsigned joy_scan_ = 0;
    bool xinput_up_ = false;
    unsigned xinput_scan_ = 0;
    Win32AudioState* audio_ = nullptr;
};

}
