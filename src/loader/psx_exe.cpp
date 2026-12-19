#include "loader/psx_exe.h"

#include <cstring>
#include <fstream>
#include <iterator>

namespace psx {
namespace {
u32 word(const std::vector<u8>& d, size_t off) {
    u32 v;
    std::memcpy(&v, &d[off], 4);
    return v;
}
}

bool load_psx_exe(const std::string& path, PsxExe& out, std::string& error) {
    std::ifstream f(path, std::ios::binary);
    if (!f) {
        error = "cannot open " + path;
        return false;
    }
    std::vector<u8> d((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    if (d.size() < 0x800 || std::memcmp(d.data(), "PS-X EXE", 8) != 0) {
        error = "not a PS-X EXE file";
        return false;
    }
    out.pc = word(d, 0x10);
    out.gp = word(d, 0x14);
    out.dest = word(d, 0x18);
    const u32 size = word(d, 0x1C);
    out.sp_base = word(d, 0x30);
    out.sp_offset = word(d, 0x34);
    const size_t avail = d.size() - 0x800;
    out.text.assign(d.begin() + 0x800, d.begin() + 0x800 + (size < avail ? size : avail));
    return true;
}

}
