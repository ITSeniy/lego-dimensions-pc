// libkernel: scePthreadMutex*, scePthreadMutexattr*, scePthreadCond*, scePthreadAttr*.
//
// ScePthreadMutex / ScePthreadCond / *attr sao ponteiros opacos: o jogo guarda um ponteiro e
// nos alocamos o objeto de verdade no heap. Mutex = CRITICAL_SECTION (recursiva por natureza),
// com dono e contagem proprios para reproduzir os tipos nao recursivos do Orbis.
#include <cinttypes>
#include <cstdio>
#include <cstring>

#ifdef _WIN32
#include <windows.h>
#else
#include <cerrno>
#include <chrono>
#include <condition_variable>
#include <ctime>
#include <mutex>
#include <pthread.h>
#include <sched.h>
#include <sys/syscall.h>
#include <unistd.h>
#endif

#include "common/platform.h"
#include "hle/overrides/hle_override.h"
#include "runtime/crash_handler.h"
#include "runtime/orbis_tls.h"

namespace {

using namespace hle;

constexpr u32 kMutexMagic = 0x4D545831; // "MTX1"
constexpr u32 kCondMagic = 0x434E4431;  // "CND1"

// Tipos de mutex do Orbis
constexpr int kTypeErrorCheck = 1;
constexpr int kTypeRecursive = 2;
constexpr int kTypeNormal = 3;
constexpr int kTypeAdaptive = 4;

// Inicializadores estaticos: SCE_PTHREAD_MUTEX_INITIALIZER = NULL,
// SCE_PTHREAD_ADAPTIVE_MUTEX_INITIALIZER = (void*)1.
constexpr u64 kStaticAdaptive = 1;

struct HostMutex {
    u32 magic = kMutexMagic;
    int type = kTypeErrorCheck;
#ifdef _WIN32
    CRITICAL_SECTION cs;
    DWORD owner = 0;
#else
    pthread_mutex_t mtx;
    u64 owner = 0;
#endif
    u32 count = 0;
    char name[32] = {};
};

struct HostMutexAttr {
    int type = kTypeErrorCheck;
    int protocol = 0;
};

struct HostCond {
    u32 magic = kCondMagic;
#ifdef _WIN32
    CONDITION_VARIABLE cv;
#else
    pthread_cond_t cv;
#endif
    char name[32] = {};
};

struct HostThreadAttr {
    u64 stack_size = 0x10000;
    u64 affinity = 0x7F;
    int detach_state = 0;
};

using GuestMutex = HostMutex*;
using GuestMutexAttr = HostMutexAttr*;
using GuestCond = HostCond*;
using GuestThreadAttr = HostThreadAttr*;

#ifdef _WIN32
SRWLOCK g_lazy_lock = SRWLOCK_INIT; // protege a criacao preguicosa de mutex/cond estaticos
#else
std::mutex g_lazy_lock;
#endif

// 4.4.25: leituras de memoria do jogo a partir de um handle. O jogo guarda o ponteiro do mutex dentro de structs
// dele; se esse ponteiro estiver corrompido/solto (troca de personagem, cutscene, thread do audio) o magic check
// lia memoria invalida e derrubava o processo - era o crash do Ngs2WatchThread em `cmp dword ptr [rdi], 0x4D545831`.
// Estas funcoes nunca falham: validam faixa canonica + GuardedReadScope (para o VEH liberar o __except) e devolvem false.
inline bool LooksCanonical(const void* p) {
    const u64 a = reinterpret_cast<u64>(p);
    return a >= 0x10000 && a < 0x0000800000000000ULL;
}

bool ReadGuestPtr(const void* at, void** out) {
    if (!LooksCanonical(at)) {
        return false;
    }
    return platform::GuardedRead(at, out);
}

bool ReadGuestU32(const void* at, u32* out) {
    if (!LooksCanonical(at)) {
        return false;
    }
    return platform::GuardedRead(at, out);
}

void WarnBadHandle(const char* what, const void* value) {
    static std::atomic<int> loud{0};
    if (loud.fetch_add(1) < 8) {
        std::printf("[SYNC] %s: handle invalido %p (o jogo guardou um ponteiro morto); devolvendo EINVAL\n", what,
                    value);
        std::fflush(stdout);
    }
}

HostMutex* CreateMutex_(int type, const char* name) {
    auto* m = new HostMutex;
    m->type = type;
#ifdef _WIN32
    InitializeCriticalSection(&m->cs);
#else
    pthread_mutexattr_t ma;
    pthread_mutexattr_init(&ma);
    pthread_mutexattr_settype(&ma, PTHREAD_MUTEX_RECURSIVE);
    pthread_mutex_init(&m->mtx, &ma);
    pthread_mutexattr_destroy(&ma);
#endif
    if (name) {
        std::strncpy(m->name, name, sizeof(m->name) - 1);
    }
    return m;
}

HostCond* CreateCond_(const char* name) {
    auto* c = new HostCond;
#ifdef _WIN32
    InitializeConditionVariable(&c->cv);
#else
    pthread_condattr_t ca;
    pthread_condattr_init(&ca);
    pthread_condattr_setclock(&ca, CLOCK_MONOTONIC);
    pthread_cond_init(&c->cv, &ca);
    pthread_condattr_destroy(&ca);
#endif
    if (name) {
        std::strncpy(c->name, name, sizeof(c->name) - 1);
    }
    return c;
}

bool IsStatic(const void* handle) {
    return reinterpret_cast<u64>(handle) <= kStaticAdaptive;
}

// Devolve o mutex do host, criando-o se o jogo usou um inicializador estatico.
HostMutex* GetMutex_(GuestMutex* guest) {
    if (!guest) {
        return nullptr;
    }
    void* raw = nullptr;
    if (!ReadGuestPtr(guest, &raw)) {
        WarnBadHandle("mutex", guest);
        return nullptr; // 4.5: erro de handle (como na 4.4), sem o mutex global compartilhado
    }
    HostMutex* m = static_cast<HostMutex*>(raw);
    if (IsStatic(m)) {
#ifdef _WIN32
        AcquireSRWLockExclusive(&g_lazy_lock);
#else
        g_lazy_lock.lock();
#endif
        void* recheck = nullptr;
        if (ReadGuestPtr(guest, &recheck)) {
            m = static_cast<HostMutex*>(recheck);
            if (IsStatic(m)) {
                m = CreateMutex_(reinterpret_cast<u64>(m) == kStaticAdaptive ? kTypeAdaptive : kTypeErrorCheck,
                                 "static");
                *guest = m;
            }
        } else {
            m = nullptr;
        }
#ifdef _WIN32
        ReleaseSRWLockExclusive(&g_lazy_lock);
#else
        g_lazy_lock.unlock();
#endif
    }
    // 4.5: handle invalido volta a dar erro (como na 4.4). O "mutex interno" unico da 4.4.25 juntava threads que
    // nao tem nada a ver numa mesma trava (e um unlock de outra thread num CRITICAL_SECTION trava o processo).
    u32 magic = 0;
    if (!m || !ReadGuestU32(m, &magic)) {
        WarnBadHandle("mutex", m);
        return nullptr;
    }
    if (magic != kMutexMagic) {
        WarnBadHandle("mutex", m); // ponteiro velho (destruido) ou de outro tipo
        return nullptr;
    }
    return m;
}

HostMutex* GetMutex(GuestMutex* guest) {
    return GetMutex_(guest);
}

HostCond* GetCond(GuestCond* guest) {
    if (!guest) {
        return nullptr;
    }
    void* raw = nullptr;
    if (!ReadGuestPtr(guest, &raw)) {
        return nullptr;
    }
    HostCond* c = static_cast<HostCond*>(raw);
    if (!c) {
#ifdef _WIN32
        AcquireSRWLockExclusive(&g_lazy_lock);
#else
        g_lazy_lock.lock();
#endif
        void* recheck = nullptr;
        if (ReadGuestPtr(guest, &recheck)) {
            c = static_cast<HostCond*>(recheck);
            if (!c) {
                c = CreateCond_("static");
                *guest = c;
            }
        } else {
            c = nullptr;
        }
#ifdef _WIN32
        ReleaseSRWLockExclusive(&g_lazy_lock);
#else
        g_lazy_lock.unlock();
#endif
    }
    u32 magic = 0;
    return ReadGuestU32(c, &magic) && magic == kCondMagic ? c : nullptr;
}

// ---- mutexattr -------------------------------------------------------------
HLE_IMPL(int, scePthreadMutexattrInit, GuestMutexAttr* attr) {
    HLE_QUIET("%p", static_cast<void*>(attr));
    if (!attr) {
        return err::kEINVAL;
    }
    *attr = new HostMutexAttr;
    return err::OK;
}
HLE_OVERRIDE(scePthreadMutexattrInit);

HLE_IMPL(int, scePthreadMutexattrDestroy, GuestMutexAttr* attr) {
    HLE_QUIET("%p", static_cast<void*>(attr));
    if (!attr || !*attr) {
        return err::kEINVAL;
    }
    delete *attr;
    *attr = nullptr;
    return err::OK;
}
HLE_OVERRIDE(scePthreadMutexattrDestroy);

HLE_IMPL(int, scePthreadMutexattrSettype, GuestMutexAttr* attr, int type) {
    HLE_QUIET("%p type=%d", static_cast<void*>(attr), type);
    if (!attr || !*attr || type < kTypeErrorCheck || type > kTypeAdaptive) {
        return err::kEINVAL;
    }
    (*attr)->type = type;
    return err::OK;
}
HLE_OVERRIDE(scePthreadMutexattrSettype);

// ---- mutex -----------------------------------------------------------------
HLE_IMPL(int, scePthreadMutexInit, GuestMutex* mutex, const GuestMutexAttr* attr, const char* name) {
    if (!mutex) {
        return err::kEINVAL;
    }
    const int type = (attr && *attr) ? (*attr)->type : kTypeErrorCheck;
    *mutex = CreateMutex_(type, name);
    HLE_QUIET("%p type=%d name=%s", static_cast<void*>(mutex), type, name ? name : "(unnamed)");
    return err::OK;
}
HLE_OVERRIDE(scePthreadMutexInit);

HLE_IMPL(int, scePthreadMutexDestroy, GuestMutex* mutex) {
    HLE_QUIET("%p", static_cast<void*>(mutex));
    if (!mutex) {
        return err::kEINVAL;
    }
    void* raw = nullptr;
    if (!ReadGuestPtr(mutex, &raw)) {
        WarnBadHandle("mutex_destroy", mutex);
        return err::kEINVAL;
    }
    HostMutex* m = static_cast<HostMutex*>(raw);
    if (IsStatic(m)) {
        return err::OK; // estatico que nunca chegou a ser usado
    }
    u32 magic = 0;
    if (!ReadGuestU32(m, &magic) || magic != kMutexMagic) {
        return err::kEINVAL;
    }
    if (m->count) {
        return err::kEBUSY;
    }
    // 4.4.25: o bloco NAO e' liberado (nem DeleteCriticalSection e' chamado) porque outra thread pode ja ter
    // passado do magic check e estar entrando na CRITICAL_SECTION. Tombstone via magic = 0 evita UAF/crash.
    m->magic = 0;
    *mutex = nullptr;
    return err::OK;
}
HLE_OVERRIDE(scePthreadMutexDestroy);

int LockImpl(HostMutex* m, bool try_only) {
#ifdef _WIN32
    if (try_only) {
        if (!TryEnterCriticalSection(&m->cs)) {
            return err::kEBUSY;
        }
    } else {
        EnterCriticalSection(&m->cs);
    }
#else
    if (try_only) {
        if (pthread_mutex_trylock(&m->mtx) != 0) {
            return err::kEBUSY;
        }
    } else {
        pthread_mutex_lock(&m->mtx);
    }
#endif
    if (m->count && m->type != kTypeRecursive) {
#ifdef _WIN32
        LeaveCriticalSection(&m->cs);
#else
        pthread_mutex_unlock(&m->mtx);
#endif
        if (try_only) {
            return err::kEBUSY;
        }
        if (m->type != kTypeErrorCheck) {
            log::Call("scePthreadMutexLock", 0, "WARNING: relocking non-recursive mutex '%s' (deadlock on Orbis)",
                      m->name);
        }
        return err::kEDEADLK;
    }
    m->owner = platform::CurrentTid();
    ++m->count;
    return err::OK;
}

HLE_IMPL(int, scePthreadMutexLock, GuestMutex* mutex) {
    HLE_QUIET("%p", static_cast<void*>(mutex));
    HostMutex* m = GetMutex(mutex);
    return m ? LockImpl(m, false) : err::kEINVAL;
}
HLE_OVERRIDE(scePthreadMutexLock);

HLE_IMPL(int, scePthreadMutexTrylock, GuestMutex* mutex) {
    HLE_QUIET("%p", static_cast<void*>(mutex));
    HostMutex* m = GetMutex(mutex);
    return m ? LockImpl(m, true) : err::kEINVAL;
}
HLE_OVERRIDE(scePthreadMutexTrylock);

HLE_IMPL(int, scePthreadMutexUnlock, GuestMutex* mutex) {
    HLE_QUIET("%p", static_cast<void*>(mutex));
    HostMutex* m = GetMutex(mutex);
    if (!m) {
        return err::kEINVAL;
    }
    if (!m->count || m->owner != platform::CurrentTid()) {
        return err::kEPERM;
    }
    if (--m->count == 0) {
        m->owner = 0;
    }
#ifdef _WIN32
    LeaveCriticalSection(&m->cs);
#else
    pthread_mutex_unlock(&m->mtx);
#endif
    return err::OK;
}
HLE_OVERRIDE(scePthreadMutexUnlock);

// ---- cond ------------------------------------------------------------------
HLE_IMPL(int, scePthreadCondattrInit, void** attr) {
    HLE_QUIET("%p", static_cast<void*>(attr));
    if (!attr) {
        return err::kEINVAL;
    }
    *attr = new u64(0);
    return err::OK;
}
HLE_OVERRIDE(scePthreadCondattrInit);

HLE_IMPL(int, scePthreadCondattrDestroy, void** attr) {
    HLE_QUIET("%p", static_cast<void*>(attr));
    if (!attr || !*attr) {
        return err::kEINVAL;
    }
    delete static_cast<u64*>(*attr);
    *attr = nullptr;
    return err::OK;
}
HLE_OVERRIDE(scePthreadCondattrDestroy);

HLE_IMPL(int, scePthreadCondInit, GuestCond* cond, const void* attr, const char* name) {
    if (!cond) {
        return err::kEINVAL;
    }
    *cond = CreateCond_(name);
    HLE_QUIET("%p name=%s", static_cast<void*>(cond), name ? name : "(unnamed)");
    return err::OK;
}
HLE_OVERRIDE(scePthreadCondInit);

HLE_IMPL(int, scePthreadCondDestroy, GuestCond* cond) {
    HLE_QUIET("%p", static_cast<void*>(cond));
    if (!cond) {
        return err::kEINVAL;
    }
    void* raw = nullptr;
    if (!ReadGuestPtr(cond, &raw)) {
        WarnBadHandle("cond_destroy", cond);
        return err::kEINVAL;
    }
    if (HostCond* c = static_cast<HostCond*>(raw)) {
        u32 magic = 0;
        if (!ReadGuestU32(c, &magic) || magic != kCondMagic) {
            return err::kEINVAL;
        }
        // Tombstone like HostMutex instead of delete, avoiding UAF if another thread races in Signal/Wait.
        c->magic = 0;
        *cond = nullptr;
    }
    return err::OK;
}
HLE_OVERRIDE(scePthreadCondDestroy);

HLE_IMPL(int, scePthreadCondSignal, GuestCond* cond) {
    HLE_QUIET("%p", static_cast<void*>(cond));
    HostCond* c = GetCond(cond);
    if (!c) {
        return err::kEINVAL;
    }
#ifdef _WIN32
    WakeConditionVariable(&c->cv);
#else
    pthread_cond_signal(&c->cv);
#endif
    return err::OK;
}
HLE_OVERRIDE(scePthreadCondSignal);

HLE_IMPL(int, scePthreadCondBroadcast, GuestCond* cond) {
    HLE_QUIET("%p", static_cast<void*>(cond));
    HostCond* c = GetCond(cond);
    if (!c) {
        return err::kEINVAL;
    }
#ifdef _WIN32
    WakeAllConditionVariable(&c->cv);
#else
    pthread_cond_broadcast(&c->cv);
#endif
    return err::OK;
}
HLE_OVERRIDE(scePthreadCondBroadcast);

int WaitImpl(GuestCond* cond, GuestMutex* mutex, bool timed, u32 micros) {
    HostCond* c = GetCond(cond);
    HostMutex* m = GetMutex(mutex);
    if (!c || !m) {
        return err::kEINVAL;
    }
    if (m->count != 1 || m->owner != platform::CurrentTid()) {
        return err::kEPERM; // precisa estar travado exatamente uma vez por esta thread
    }
    m->count = 0;
    m->owner = 0;
    runtime::WaitScope waiting("scePthreadCondWait");
#ifdef _WIN32
    const DWORD timeout_ms = timed ? (micros / 1000 + (micros % 1000 ? 1 : 0)) : INFINITE;
    const bool ok = SleepConditionVariableCS(&c->cv, &m->cs, timeout_ms) != 0;
#else
    bool ok = true;
    if (!timed) {
        pthread_cond_wait(&c->cv, &m->mtx);
    } else {
        struct timespec ts{};
        clock_gettime(CLOCK_MONOTONIC, &ts);
        const u64 ns = static_cast<u64>(ts.tv_nsec) + static_cast<u64>(micros) * 1000ULL;
        ts.tv_sec += static_cast<time_t>(ns / 1000000000ULL);
        ts.tv_nsec = static_cast<long>(ns % 1000000000ULL);
        ok = pthread_cond_timedwait(&c->cv, &m->mtx, &ts) != ETIMEDOUT;
    }
#endif
    m->owner = platform::CurrentTid();
    m->count = 1;
    return ok ? err::OK : err::kETIMEDOUT;
}

HLE_IMPL(int, scePthreadCondWait, GuestCond* cond, GuestMutex* mutex) {
    HLE_QUIET("%p mutex=%p", static_cast<void*>(cond), static_cast<void*>(mutex));
    return WaitImpl(cond, mutex, false, 0);
}
HLE_OVERRIDE(scePthreadCondWait);

HLE_IMPL(int, scePthreadCondTimedwait, GuestCond* cond, GuestMutex* mutex, u32 micros) {
    HLE_QUIET("%p mutex=%p %u us", static_cast<void*>(cond), static_cast<void*>(mutex), micros);
    return WaitImpl(cond, mutex, true, micros);
}
HLE_OVERRIDE(scePthreadCondTimedwait);

// ---- atributos de thread -----------------------------------------------------
HLE_IMPL(int, scePthreadAttrInit, GuestThreadAttr* attr) {
    HLE_QUIET("%p", static_cast<void*>(attr));
    if (!attr) {
        return err::kEINVAL;
    }
    *attr = new HostThreadAttr;
    return err::OK;
}
HLE_OVERRIDE(scePthreadAttrInit);

HLE_IMPL(int, scePthreadAttrDestroy, GuestThreadAttr* attr) {
    HLE_QUIET("%p", static_cast<void*>(attr));
    if (!attr || !*attr) {
        return err::kEINVAL;
    }
    delete *attr;
    *attr = nullptr;
    return err::OK;
}
HLE_OVERRIDE(scePthreadAttrDestroy);

HLE_IMPL(int, scePthreadAttrSetstacksize, GuestThreadAttr* attr, u64 size) {
    HLE_TRACE("stack=0x%" PRIx64, size);
    if (!attr || !*attr) {
        return err::kEINVAL;
    }
    (*attr)->stack_size = size;
    return err::OK;
}
HLE_OVERRIDE(scePthreadAttrSetstacksize);

HLE_IMPL(int, scePthreadAttrSetaffinity, GuestThreadAttr* attr, u64 mask) {
    HLE_TRACE("mascara=0x%" PRIx64, mask);
    if (!attr || !*attr) {
        return err::kEINVAL;
    }
    (*attr)->affinity = mask;
    return err::OK;
}
HLE_OVERRIDE(scePthreadAttrSetaffinity);

HLE_IMPL(int, scePthreadAttrSetdetachstate, GuestThreadAttr* attr, int state) {
    HLE_TRACE("detach=%d", state);
    if (!attr || !*attr) {
        return err::kEINVAL;
    }
    (*attr)->detach_state = state;
    return err::OK;
}
HLE_OVERRIDE(scePthreadAttrSetdetachstate);

HLE_IMPL(void, scePthreadYield) {
    HLE_QUIET("");
#ifdef _WIN32
    SwitchToThread();
#else
    sched_yield();
#endif
}
HLE_OVERRIDE(scePthreadYield);

// ---- threads ---------------------------------------------------------------
constexpr u32 kThreadMagic = 0x54485231; // "THR1"
// O jogo pede pilhas minusculas (ex.: 32 KiB) dimensionadas para o codigo dele; os overrides
// HLE e as APIs do sistema rodam nessa mesma pilha e precisam de mais.
constexpr u64 kMinHostStack = 2 << 20;

using ThreadEntry = void* (HLE_SYSV_ABI*)(void*);

struct HostThread {
    u32 magic = kThreadMagic;
#ifdef _WIN32
    HANDLE handle = nullptr;
#else
    pthread_t handle{};
    std::mutex start_mtx;
    std::condition_variable start_cv;
    bool ready = false;
#endif
    ThreadEntry entry = nullptr;
    void* arg = nullptr;
    void* result = nullptr;
    char name[32] = {};
    runtime::GuestThread* registry = nullptr;
};

thread_local HostThread* t_self = nullptr;

void FinishThread(HostThread* thread, void* result) {
    thread->result = result;
    if (thread->registry) {
        runtime::UnregisterThread(thread->registry);
    }
    runtime::ReleaseTlsForCurrentThread();
}

#ifdef _WIN32
DWORD WINAPI ThreadTrampoline(void* param) {
#else
void* ThreadTrampoline(void* param) {
#endif
    auto* thread = static_cast<HostThread*>(param);
#ifndef _WIN32
    {
        std::unique_lock lock(thread->start_mtx);
        thread->start_cv.wait(lock, [thread] { return thread->ready; });
    }
    pthread_setname_np(pthread_self(), std::string(thread->name).substr(0, 15).c_str());
#endif
    t_self = thread;
    thread->registry = runtime::RegisterCurrentThread(thread->name);
    // Antes de qualquer instrucao do jogo: TCB/TLS proprio no slot que o patcher de FS le.
    if (!runtime::SetupTlsForCurrentThread()) {
        log::Fatal("thread '%s': could not initialize Orbis TLS", thread->name);
    }
    log::Call("scePthreadCreate", reinterpret_cast<u64>(thread->entry), "thread '%s' started, tcb=%p, arg=%p",
              thread->name, static_cast<void*>(runtime::CurrentTcb()), thread->arg);
    void* result = thread->entry(thread->arg);
    log::Call("scePthreadCreate", reinterpret_cast<u64>(thread->entry), "thread '%s' returned %p", thread->name,
              result);
    FinishThread(thread, result);
#ifdef _WIN32
    return 0;
#else
    return nullptr;
#endif
}

HLE_IMPL(int, scePthreadCreate, HostThread** out, const GuestThreadAttr* attr, ThreadEntry entry, void* arg,
         const char* name) {
    if (!out || !entry) {
        return err::kEINVAL;
    }
    auto* thread = new HostThread;
    thread->entry = entry;
    thread->arg = arg;
    std::strncpy(thread->name, name && *name ? name : "unnamed", sizeof(thread->name) - 1);
    const u64 requested = (attr && *attr) ? (*attr)->stack_size : 0;
    const u64 stack = requested > kMinHostStack ? requested : kMinHostStack;
#ifdef _WIN32
    thread->handle = CreateThread(nullptr, stack, ThreadTrampoline, thread, CREATE_SUSPENDED, nullptr);
    if (!thread->handle) {
        delete thread;
        HLE_TRACE("\"%s\" -> CreateThread failed (%lu)", name ? name : "", GetLastError());
        return err::kEAGAIN;
    }
    *out = thread;
    HLE_TRACE("\"%s\" entry=%p arg=%p requested stack=0x%" PRIx64 " (host 0x%" PRIx64 ")", thread->name,
              reinterpret_cast<void*>(entry), arg, requested, stack);
    ResumeThread(thread->handle);
#else
    pthread_attr_t pa;
    pthread_attr_init(&pa);
    pthread_attr_setstacksize(&pa, stack);
    const int rc = pthread_create(&thread->handle, &pa, ThreadTrampoline, thread);
    pthread_attr_destroy(&pa);
    if (rc != 0) {
        delete thread;
        HLE_TRACE("\"%s\" -> pthread_create failed (%d)", name ? name : "", rc);
        return err::kEAGAIN;
    }
    *out = thread;
    HLE_TRACE("\"%s\" entry=%p arg=%p requested stack=0x%" PRIx64 " (host 0x%" PRIx64 ")", thread->name,
              reinterpret_cast<void*>(entry), arg, requested, stack);
    {
        std::lock_guard lock(thread->start_mtx);
        thread->ready = true;
    }
    thread->start_cv.notify_one();
#endif
    return err::OK;
}
HLE_OVERRIDE(scePthreadCreate);

HLE_IMPL(int, scePthreadJoin, HostThread* thread, void** result) {
    if (!thread || thread->magic != kThreadMagic) {
        return err::kEINVAL;
    }
    HLE_TRACE("\"%s\"", thread->name);
    {
        runtime::WaitScope waiting("scePthreadJoin");
#ifdef _WIN32
        WaitForSingleObject(thread->handle, INFINITE);
#else
        pthread_join(thread->handle, nullptr);
#endif
    }
    if (result) {
        *result = thread->result;
    }
#ifdef _WIN32
    CloseHandle(thread->handle);
#endif
    thread->magic = 0;
    delete thread;
    return err::OK;
}
HLE_OVERRIDE(scePthreadJoin);

HLE_IMPL(void, scePthreadExit, void* result) {
    HLE_TRACE("%p", result);
    if (!t_self) {
        std::printf("\nThe main thread called scePthreadExit.\n");
        log::Shutdown(0);
    }
    FinishThread(t_self, result);
#ifdef _WIN32
    ExitThread(0);
#else
    pthread_exit(nullptr);
#endif
}
HLE_OVERRIDE(scePthreadExit);

// Prioridades do Orbis nao sao mapeadas: todas as threads rodam com prioridade normal.
HLE_IMPL(int, scePthreadSetprio, HostThread* thread, int priority) {
    HLE_TRACE("\"%s\" prio=%d (ignored)", thread && thread->magic == kThreadMagic ? thread->name : "?", priority);
    return err::OK;
}
HLE_OVERRIDE(scePthreadSetprio);

} // namespace
