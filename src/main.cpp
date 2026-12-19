#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <string>
#include <system_error>
#include <thread>
#include <vector>

#include "common/log.h"
#include "core/system.h"

#ifdef _WIN32
#include "frontend/win32_frontend.h"
using Frontend = psx::Win32Frontend;
#define PSX_HAVE_WINDOW 1
#endif

using namespace psx;
namespace fs = std::filesystem;

namespace {

constexpr std::uintmax_t kBiosSize = 512 * 1024;

void usage(const char* argv0) {
    std::printf(
        "ps1emu - a PlayStation 1 emulator prototype\n\n"
        "Usage: %s [bios.bin] [game.cue | game.bin | game.iso] [options]\n\n"
        "Files can be given in any order; their type is detected automatically\n"
        "(a 512 KiB .bin is the BIOS, .cue/.bin/.iso/.img are discs, .exe is a PS-X EXE).\n"
        "If no BIOS is given, a 512 KiB file in a 'bios' folder is used.\n\n"
        "Options:\n"
        "  --bios <file>        BIOS image\n"
        "  --disc <file>        Disc image (.cue, .bin, .iso)\n"
        "  --exe <file>         Sideload a PS-X EXE once the BIOS reaches the shell\n"
        "  --headless           Run without a window\n"
        "  --frames <n>         Headless: number of frames to run (default 300)\n"
        "  --dump-frame <file>  Headless: write the last frame as an image (.bmp or .ppm)\n"
        "  --cd-speed <n>       Speed up disc loading n times (1 = real speed, try 4)\n"
        "  --no-tty             Do not print BIOS TTY output\n"
        "  -v / -vv             Verbose logging (info / trace)\n"
        "  -h, --help           Show this help\n\n"
        "Controls: arrows = D-pad, X/Z/S/A = Cross/Circle/Triangle/Square,\n"
        "          Q/W = L1/R1, 1/2 = L2/R2, Enter = Start, Backspace = Select,\n"
        "          Tab (hold) = fast forward, F12 = screenshot, F11 = dump VRAM, Esc = quit\n",
        argv0);
}

std::string lower(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(), [](unsigned char c) { return std::tolower(c); });
    return s;
}

enum class Kind { Bios, Disc, Exe, Unknown };

Kind classify(const std::string& path) {
    std::error_code ec;
    const std::string ext = lower(fs::path(path).extension().string());
    if (ext == ".cue") return Kind::Disc;
    if (ext == ".exe") return Kind::Exe;
    if (ext == ".rom") return Kind::Bios;
    if (ext == ".bin" || ext == ".img" || ext == ".iso") {
        const auto size = fs::file_size(path, ec);
        if (!ec && size == kBiosSize) return Kind::Bios;
        return Kind::Disc;
    }
    return Kind::Unknown;
}

std::string find_bios(const char* argv0) {
    std::error_code ec;
    std::vector<fs::path> dirs = {"bios"};
    const fs::path exe_dir = fs::absolute(argv0, ec).parent_path();
    for (const char* up : {"", "..", "../..", "../../.."}) dirs.push_back(exe_dir / up / "bios");
    dirs.push_back(".");
    for (const auto& d : dirs) {
        if (!fs::is_directory(d, ec)) continue;
        for (const auto& entry : fs::directory_iterator(d, ec)) {
            std::error_code e2;
            if (entry.is_regular_file(e2) && entry.file_size(e2) == kBiosSize) return entry.path().string();
        }
    }
    return {};
}

bool write_bmp(const std::string& path, const Gpu::Frame& f) {
    FILE* fp = std::fopen(path.c_str(), "wb");
    if (!fp) return false;
    const int row = (f.width * 3 + 3) & ~3;
    const std::uint32_t size = 54u + static_cast<std::uint32_t>(row) * static_cast<std::uint32_t>(f.height);
    unsigned char h[54] = {'B', 'M'};
    auto put32 = [&](int off, std::uint32_t v) { for (int i = 0; i < 4; ++i) h[off + i] = static_cast<unsigned char>(v >> (8 * i)); };
    put32(2, size);
    put32(10, 54);
    put32(14, 40);
    put32(18, static_cast<std::uint32_t>(f.width));
    put32(22, static_cast<std::uint32_t>(f.height));
    h[26] = 1;
    h[28] = 24;
    put32(34, size - 54);
    std::fwrite(h, 1, 54, fp);
    std::vector<unsigned char> line(static_cast<size_t>(row), 0);
    for (int y = f.height - 1; y >= 0; --y) {
        for (int x = 0; x < f.width; ++x) {
            const u32 p = f.pixels[static_cast<size_t>(y) * f.width + x];
            line[x * 3 + 0] = static_cast<unsigned char>(p);
            line[x * 3 + 1] = static_cast<unsigned char>(p >> 8);
            line[x * 3 + 2] = static_cast<unsigned char>(p >> 16);
        }
        std::fwrite(line.data(), 1, line.size(), fp);
    }
    std::fclose(fp);
    return true;
}

bool write_ppm(const std::string& path, const Gpu::Frame& f) {
    FILE* fp = std::fopen(path.c_str(), "wb");
    if (!fp) return false;
    std::fprintf(fp, "P6\n%d %d\n255\n", f.width, f.height);
    for (u32 p : f.pixels) {
        const unsigned char rgb[3] = {static_cast<unsigned char>(p >> 16), static_cast<unsigned char>(p >> 8),
                                      static_cast<unsigned char>(p)};
        std::fwrite(rgb, 1, 3, fp);
    }
    std::fclose(fp);
    return true;
}

bool write_image(const std::string& path, const Gpu::Frame& f) {
    return lower(fs::path(path).extension().string()) == ".ppm" ? write_ppm(path, f) : write_bmp(path, f);
}

void save_image(const char* prefix, const Gpu::Frame& f) {
    static int counter = 0;
    char name[64];
    std::snprintf(name, sizeof(name), "%s_%03d.bmp", prefix, ++counter);
    if (write_image(name, f)) std::printf("Saved %s\n", fs::absolute(name).string().c_str());
    else std::fprintf(stderr, "error: cannot write %s\n", name);
}

}

int main(int argc, char** argv) {
    std::string bios_path, disc_path, exe_path, dump_path;
    bool headless = false, tty = true;
    int frames = 300;
    int cd_speed = 1;

    for (int i = 1; i < argc; ++i) {
        const std::string a = argv[i];
        if (a == "-h" || a == "--help") { usage(argv[0]); return 0; }
        else if (a == "--headless") headless = true;
        else if (a == "--no-tty") tty = false;
        else if (a == "-v") logging::set_level(logging::Level::Info);
        else if (a == "-vv") logging::set_level(logging::Level::Trace);
        else if (a == "--bios" && i + 1 < argc) bios_path = argv[++i];
        else if (a == "--disc" && i + 1 < argc) disc_path = argv[++i];
        else if (a == "--exe" && i + 1 < argc) exe_path = argv[++i];
        else if (a == "--cd-speed" && i + 1 < argc) cd_speed = std::atoi(argv[++i]);
        else if (a == "--frames" && i + 1 < argc) frames = std::atoi(argv[++i]);
        else if (a == "--dump-frame" && i + 1 < argc) dump_path = argv[++i];
        else if (!a.empty() && a[0] != '-') {
            switch (classify(a)) {
            case Kind::Bios: bios_path = a; break;
            case Kind::Disc: disc_path = a; break;
            case Kind::Exe: exe_path = a; break;
            default:
                if (bios_path.empty()) bios_path = a;
                else disc_path = a;
                break;
            }
        } else {
            std::fprintf(stderr, "unknown argument: %s\n", a.c_str());
            usage(argv[0]);
            return 1;
        }
    }

    if (bios_path.empty()) bios_path = find_bios(argv[0]);
    if (bios_path.empty()) {
        std::fprintf(stderr,
                     "error: no BIOS found.\n"
                     "Put your 512 KiB BIOS file (e.g. SCPH1001.BIN) in a folder named 'bios' next to the\n"
                     "project, or pass it explicitly:  ps1emu <bios.bin> [game.cue]\n");
        return 1;
    }
    std::printf("BIOS: %s\n", bios_path.c_str());

    System sys;
    std::string err;
    if (!sys.load_bios_file(bios_path, err)) {
        std::fprintf(stderr, "error: %s\n", err.c_str());
        return 1;
    }
    if (!disc_path.empty()) {
        if (!sys.load_disc(disc_path, err)) {
            std::fprintf(stderr, "error: %s\n", err.c_str());
            return 1;
        }
        const DiscImage* d = sys.disc();
        std::printf("Disc: %s (%d sectors, %u track(s), region %s)\n", d->name().c_str(), d->total_sectors(),
                    static_cast<unsigned>(d->tracks().size()), d->license_region().empty() ? "unknown" : d->license_region().c_str());
    }
    sys.set_cd_speed(static_cast<u32>(cd_speed < 1 ? 1 : cd_speed));
    if (!exe_path.empty()) {
        PsxExe exe;
        if (!load_psx_exe(exe_path, exe, err)) {
            std::fprintf(stderr, "error: %s\n", err.c_str());
            return 1;
        }
        sys.sideload_exe(std::move(exe));
    }
    if (tty) {
        sys.cpu().set_tty_callback([](char c) {
            std::fputc(c, stdout);
            std::fflush(stdout);
        });
    }

#ifdef PSX_HAVE_WINDOW
    if (!headless) {
        Frontend frontend;
        const std::string title = sys.disc() ? "ps1emu - " + sys.disc()->name() : std::string("ps1emu");
        if (!frontend.init(title.c_str(), 640, 480)) {
            std::fprintf(stderr, "error: could not create window\n");
            return 1;
        }
        using clock = std::chrono::steady_clock;
        const auto frame_time = std::chrono::microseconds(16683);
        Gpu::Frame frame;
        auto next = clock::now();
        auto fps_time = clock::now();
        int fps_frames = 0;
        while (frontend.poll(sys.pad())) {
            sys.run_frame();
            frontend.queue_audio(sys.take_audio_samples());
            sys.gpu().render_frame(frame);
            frontend.present(frame);
            if (frontend.take_screenshot()) save_image("screenshot", frame);
            if (frontend.take_vram_dump()) {
                Gpu::Frame vram;
                sys.gpu().render_vram(vram);
                save_image("vram", vram);
            }
            ++fps_frames;
            if (clock::now() - fps_time >= std::chrono::seconds(1)) {
                char buf[160];
                std::snprintf(buf, sizeof(buf), "%s | %d fps", title.c_str(), fps_frames);
                frontend.set_title(buf);
                fps_frames = 0;
                fps_time = clock::now();
            }
            next += frame_time;
            const auto now = clock::now();
            if (frontend.fast_forward() || next < now) next = now;
            else std::this_thread::sleep_until(next);
        }
        return 0;
    }
#else
    if (!headless) std::fprintf(stderr, "note: built without a window frontend, running headless\n");
#endif

    for (int f = 0; f < frames; ++f) sys.run_frame();
    if (!dump_path.empty()) {
        Gpu::Frame frame;
        sys.gpu().render_frame(frame);
        if (!write_image(dump_path, frame)) {
            std::fprintf(stderr, "error: cannot write %s\n", dump_path.c_str());
            return 1;
        }
        std::printf("wrote %s (%dx%d)\n", dump_path.c_str(), frame.width, frame.height);
    }
    return 0;
}
