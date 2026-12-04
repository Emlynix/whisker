// Crash notes: an exception nobody handled is written into the log
// before Windows ends the process, e.g.
// `CRASH exception C0000005 at exe+1A2B3C`, or `at 7FFA12345678` for an
// address outside the exe (a system DLL).
#include "platform/platform.hpp"

#include "platform/windows/internal.hpp"

#include <algorithm>
#include <atomic>
#include <csignal>
#include <cstdio>
#include <cstring>

#include "log.hpp"

namespace platform::crash {

namespace {

using log_::CRASH_MARK;
using log_::crash_raw;

// Let Windows go on with its own crash handling (error report, exit).
constexpr LONG CONTINUE_SEARCH = 0;
constexpr size_t LINE_MAX = 160;
// PE header: offset of the field holding the NT headers' offset.
constexpr uintptr_t PE_LFANEW = 0x3C;
// NT headers: offset of `OptionalHeader.SizeOfImage` (PE32 and PE32+).
constexpr uintptr_t PE_SIZE_OF_IMAGE = 0x50;
// Room for one number in hex, e.g. "7FFA12345678".
constexpr size_t HEX_MAX = 24;

// Where the exe is mapped, read once: the filter must not ask the
// loader (its lock may be what the crashing thread holds).
std::atomic<uintptr_t> EXE_BASE{0};
std::atomic<uintptr_t> EXE_SIZE{0};

// A line built on the stack: the heap may be what broke.
struct Line {
    uint8_t buf[LINE_MAX] = {};
    size_t len = 0;

    // Rust `Write::write_str`: whatever does not fit is cut off.
    void write(std::string_view s) {
        const size_t room = LINE_MAX - len;
        const size_t n = std::min(s.size(), room);
        std::memcpy(buf + len, s.data(), n);
        len += n;
    }

    // Rust `{:X}` / `{:08X}`: upper-case hex, `width` digits at least.
    void hex(uintptr_t v, int width) {
        char out[HEX_MAX] = {};
        const int n = std::snprintf(out, sizeof out, "%0*llX", width, static_cast<unsigned long long>(v));
        if (n <= 0) {
            return;
        }
        write(std::string_view(out, std::min(static_cast<size_t>(n), sizeof out - 1)));
    }
};

// Reads an unaligned `u32` from mapped memory.
uint32_t read_u32(uintptr_t at) {
    uint32_t v = 0;
    std::memcpy(&v, reinterpret_cast<const void*>(at), sizeof v);
    return v;
}

// `exe+1A2B3C` for an address in the exe, the bare address otherwise.
void place(Line& line, uintptr_t addr) {
    const uintptr_t base = EXE_BASE.load(std::memory_order_relaxed);
    const uintptr_t size = EXE_SIZE.load(std::memory_order_relaxed);
    const bool inside = addr >= base && addr - base < size;
    if (inside) {
        line.write("exe+");
        line.hex(addr - base, 0);
        return;
    }
    line.hex(addr, 0);
}

LONG WINAPI filter(EXCEPTION_POINTERS* info) {
    // Windows passes valid pointers for the failing thread.
    const EXCEPTION_RECORD* rec = info->ExceptionRecord;
    if (rec == nullptr) {
        return CONTINUE_SEARCH;
    }
    const uint32_t code = static_cast<uint32_t>(rec->ExceptionCode);
    const uintptr_t addr = reinterpret_cast<uintptr_t>(rec->ExceptionAddress);

    Line line;
    line.write(CRASH_MARK);
    line.write("exception ");
    line.hex(code, 8);
    line.write(" at ");
    place(line, addr);
    line.write("\n");
    // The newline must survive a cut-off line.
    line.buf[LINE_MAX - 1] = '\n';

    crash_raw(std::span<const uint8_t>(line.buf, line.len));
    return CONTINUE_SEARCH;
}

// `CRASH abort`: a failed `util::must` / `util::unreachable`, where
// Rust's panic hook wrote its note. abort() never reaches the filter.
void on_abort(int) {
    Line line;
    line.write(CRASH_MARK);
    line.write("abort\n");
    crash_raw(std::span<const uint8_t>(line.buf, line.len));
}

} // namespace

// Logs unhandled exceptions from now on.
void install() {
    // The handle of the exe is its mapped image, whose headers stay
    // readable for the life of the process.
    const uintptr_t base = reinterpret_cast<uintptr_t>(GetModuleHandleW(nullptr));
    if (base != 0) {
        const uintptr_t headers = base + read_u32(base + PE_LFANEW);
        const uintptr_t size = read_u32(headers + PE_SIZE_OF_IMAGE);
        EXE_BASE.store(base, std::memory_order_relaxed);
        EXE_SIZE.store(size, std::memory_order_relaxed);
    }
    SetUnhandledExceptionFilter(filter);
    std::signal(SIGABRT, on_abort);
}

} // namespace platform::crash
