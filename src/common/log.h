#pragma once

#if defined(__GNUC__) || defined(__clang__)
#define PSX_PRINTF_FORMAT(fmt, args) __attribute__((format(printf, fmt, args)))
#else
#define PSX_PRINTF_FORMAT(fmt, args)
#endif

namespace psx::logging {

enum class Level { Error = 0, Warn = 1, Info = 2, Trace = 3 };

void set_level(Level level);
Level level();
void print(Level level, const char* fmt, ...) PSX_PRINTF_FORMAT(2, 3);

}

#define PSX_LOG(lvl, ...)                                                              \
    do {                                                                               \
        if (static_cast<int>(::psx::logging::Level::lvl) <=                            \
            static_cast<int>(::psx::logging::level()))                                 \
            ::psx::logging::print(::psx::logging::Level::lvl, __VA_ARGS__);            \
    } while (0)
