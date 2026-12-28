#pragma once

#include <chrono>
#include <csetjmp>
#include <cstdint>
#include <cstring>
#include <thread>

#include "common/types.h"

#ifdef _WIN32
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <dlfcn.h>
#include <strings.h>
#include <sys/mman.h>
#include <sys/syscall.h>
#include <unistd.h>
#endif

namespace platform {

inline int StrCaseCmp(const char* a, const char* b) {
#ifdef _WIN32
    return _stricmp(a, b);
#else
    return strcasecmp(a, b);
#endif
}

inline int StrNCaseCmp(const char* a, const char* b, size_t n) {
#ifdef _WIN32
    return _strnicmp(a, b, n);
#else
    return strncasecmp(a, b, n);
#endif
}

inline u64 TickMs() {
#ifdef _WIN32
    return GetTickCount64();
#else
    return static_cast<u64>(std::chrono::duration_cast<std::chrono::milliseconds>(
                                std::chrono::steady_clock::now().time_since_epoch())
                                .count());
#endif
}

inline u64 CurrentTid() {
#ifdef _WIN32
    return static_cast<u64>(GetCurrentThreadId());
#else
    static thread_local u64 t_tid = 0;
    if (!t_tid) [[unlikely]] {
        t_tid = static_cast<u64>(syscall(SYS_gettid));
    }
    return t_tid;
#endif
}

inline void SleepMs(u32 ms) {
#ifdef _WIN32
    Sleep(ms);
#else
    std::this_thread::sleep_for(std::chrono::milliseconds(ms));
#endif
}

inline void* AllocPages(void* hint, size_t size, bool exec = false) {
#ifdef _WIN32
    return VirtualAlloc(hint, size, MEM_RESERVE | MEM_COMMIT,
                        exec ? PAGE_EXECUTE_READWRITE : PAGE_READWRITE);
#else
    const int prot = PROT_READ | PROT_WRITE | (exec ? PROT_EXEC : 0);
    void* p = mmap(hint, size, prot, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    return p == MAP_FAILED ? nullptr : p;
#endif
}

inline bool ProtectPages(void* addr, size_t size, bool r, bool w, bool x) {
#ifdef _WIN32
    DWORD prot = PAGE_NOACCESS;
    if (x) {
        prot = w ? PAGE_EXECUTE_READWRITE : PAGE_EXECUTE_READ;
    } else if (w) {
        prot = PAGE_READWRITE;
    } else if (r) {
        prot = PAGE_READONLY;
    }
    DWORD old = 0;
    return VirtualProtect(addr, size, prot, &old) != 0;
#else
    int prot = PROT_NONE;
    if (r) prot |= PROT_READ;
    if (w) prot |= PROT_WRITE;
    if (x) prot |= PROT_EXEC;
    return mprotect(addr, size, prot) == 0;
#endif
}

inline void FreePages(void* addr, size_t size) {
    if (!addr) return;
#ifdef _WIN32
    (void)size;
    VirtualFree(addr, 0, MEM_RELEASE);
#else
    munmap(addr, size);
#endif
}

inline void FlushICache(void* addr, size_t size) {
#ifdef _WIN32
    FlushInstructionCache(GetCurrentProcess(), addr, size);
#else
    __builtin___clear_cache(static_cast<char*>(addr), static_cast<char*>(addr) + size);
#endif
}

// Guarded memory operations (SEH on Windows, SIGSEGV/SIGBUS siglongjmp on Linux).
// Defined in runtime/crash_handler.cpp.
bool GuardedMemcpy(void* dst, const void* src, size_t n);
bool GuardedMemset(void* dst, int val, size_t n);
bool GuardedCall(void (*fn)(void*), void* ctx);
bool IsMemoryReadable(u64 address, u64 size);
void ReadProcessMemoryMb(u64* private_mb, u64* rss_mb);
#ifndef _WIN32
bool GuardedRead4(const void* src, u32* out);
bool GuardedRead8(const void* src, u64* out);
bool GuardedCopy16(void* dst, const void* src);
bool GuardedCopy32(void* dst, const void* src);
#endif

template <typename T>
inline bool GuardedRead(const void* src, T* out) {
#ifndef _WIN32
    if constexpr (sizeof(T) == 4) {
        u32 v = 0;
        if (!GuardedRead4(src, &v)) return false;
        std::memcpy(out, &v, 4);
        return true;
    } else if constexpr (sizeof(T) == 8) {
        u64 v = 0;
        if (!GuardedRead8(src, &v)) return false;
        std::memcpy(out, &v, 8);
        return true;
    }
#endif
    return GuardedMemcpy(out, src, sizeof(T));
}

template <typename T>
inline bool GuardedWrite(void* dst, const T& val) {
    return GuardedMemcpy(dst, &val, sizeof(T));
}

} // namespace platform
