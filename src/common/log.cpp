#include "common/log.h"

#include <cstdarg>
#include <cstdio>

namespace psx::logging {
namespace {
Level g_level = Level::Warn;
}

void set_level(Level l) { g_level = l; }
Level level() { return g_level; }

void print(Level l, const char* fmt, ...) {
    static const char* const names[] = {"ERROR", "WARN", "INFO", "TRACE"};
    std::fprintf(stderr, "[%s] ", names[static_cast<int>(l)]);
    va_list ap;
    va_start(ap, fmt);
    std::vfprintf(stderr, fmt, ap);
    va_end(ap);
    std::fputc('\n', stderr);
}
}
