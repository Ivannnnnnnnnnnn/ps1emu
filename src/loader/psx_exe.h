#pragma once
#include <string>
#include <vector>

#include "common/types.h"

namespace psx {

struct PsxExe {
    u32 pc = 0, gp = 0, dest = 0, sp_base = 0, sp_offset = 0;
    std::vector<u8> text;
};

bool load_psx_exe(const std::string& path, PsxExe& out, std::string& error);

}
