// One log line per event, on stdout: "<PREFIX> <TAG> …" (on the unit the boot menu writes the app's output into
// bootmenu.log on the stick; stdout is line-buffered, so a crash never loses the lines before it).
#pragma once

#include <chrono>
#include <cstdio>

namespace app
{
void logLine(const char* fmt, ...) __attribute__((format(printf, 1, 2)));

inline double nowMs() noexcept
{
    using namespace std::chrono;
    return duration<double, std::milli>(steady_clock::now().time_since_epoch()).count();
}

// Line-buffered stdout, and a fatal signal writes "CRASH …" lines before the process dies: the faulting address, pc, lr
// and sp, the thread's name, the executable mappings and the return addresses found on the stack.
void installCrashLog();
// The calling thread's name (15 characters), as the crash report and `top -H` show it; also gives the thread its own
// signal stack, so a stack overflow on it still writes the CRASH lines. The app's own threads call it first (app-main,
// loader, prober, screenshot, midi-in, midi-out); the audio thread calls it in its first Player::process(), the only
// app code that runs on it (prepare() runs on the message thread), so the 32 KB signal stack is malloc'd once in that
// first real-time period. The hardware layer's threads (hw/imx6: the panel link and strip readers) do not: hw/ does
// not depend on app/, so they keep the process name and have no signal stack (a stack overflow there dies silently).
void nameThisThread(const char* name);
} // namespace app
