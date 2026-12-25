#include "crashnote.h"

#include <windows.h>

#include <atomic>
#include <cstdio>
#include <cstring>
#include <string>

#include "camdata.h"
#include "log.h"

namespace crashnote {
namespace {

// ---- Tuning ---------------------------------------------------------------------------------------------------------
constexpr ULONGLONG kArmedMs = 5000;   // how long a rebuild is watched (the game reports it done in ~0.05 s)
constexpr ULONGLONG kAfterLoadingMs = 10000;  // how long the loading watch goes on once the player has control
constexpr int kMaxNotes = 4;           // exceptions written down in full per watch (the first ones say where)
constexpr int kMaxShortNotes = 32;     // then one line each (the last line before the game closes is the crash)
constexpr int kMaxOtherLines = 4;      // one line each for exceptions in other modules (their own guarded reads)
constexpr int kMaxFrames = 16;         // call-chain frames
constexpr int kMaxStackHits = 16;      // game addresses picked from the stack
constexpr int kStackWords = 1024;      // how far up the stack those are looked for (8 KB)
constexpr int kRegisterWords = 6;      // what each register points at, if it points at memory (8-byte words)
constexpr int kStackSlots = 32;        // the stack's first words, each with what it points at
constexpr int kSlotWords = 4;          // words shown per stack slot that points at memory

constexpr ULONGLONG kUntilDone = ~0ull;  // the loading watch: on until LoadingDone

std::atomic<ULONGLONG> g_armedUntil{0};    // the rebuild watch
std::atomic<ULONGLONG> g_loadingUntil{0};  // the loading watch
thread_local bool t_inside = false;  // an exception while writing a note is not noted (never happens: reads are checked)
std::atomic<int> g_notes{0}, g_others{0};
char g_what[128] = {};         // the rebuild watched
char g_loadingWhat[128] = {};  // the loading watched
PVOID g_handler = nullptr;
uintptr_t g_gameBase = 0, g_gameEnd = 0, g_selfBase = 0, g_selfEnd = 0;

void ImageRange(HMODULE m, uintptr_t& base, uintptr_t& end) {
    base = reinterpret_cast<uintptr_t>(m);
    const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS*>(base + reinterpret_cast<const IMAGE_DOS_HEADER*>(base)->e_lfanew);
    end = base + nt->OptionalHeader.SizeOfImage;
}

// Whether an exception at a is the game's (or ours, or in no module: a call through a bad pointer). Other modules'
// exceptions are their own guarded reads (True First Person Camera's, several a frame at the title screen).
bool Ours(uintptr_t a) {
    if ((a >= g_gameBase && a < g_gameEnd) || (a >= g_selfBase && a < g_selfEnd)) return true;
    HMODULE m = nullptr;
    return !GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                               reinterpret_cast<LPCSTR>(a), &m) || !m;
}

// Character Editor's own guarded reads and writes (camdata::SafeRead / SafeWrite: a memcpy inside __try) fault on purpose
// when the place is not readable; they handle it themselves, so they are not noted. The memcpy is a leaf: its return
// address, at the top of the stack, is inside one of them. (0.5.0's game test: a crash note for a guarded read.)
constexpr uintptr_t kGuardedBytes = 0x80;  // the size of SafeRead / SafeWrite's code, at most
bool Guarded(const CONTEXT* c) {
    if (!(c->Rip >= g_selfBase && c->Rip < g_selfEnd)) return false;
    uintptr_t ret = 0;
    if (!camdata::SafeRead(c->Rsp, &ret, sizeof ret)) return false;
    for (uintptr_t f : {reinterpret_cast<uintptr_t>(&camdata::SafeRead), reinterpret_cast<uintptr_t>(&camdata::SafeWrite)})
        if (ret >= f && ret < f + kGuardedBytes) return true;
    return false;
}

bool Watched(DWORD code) {
    switch (code) {
        case EXCEPTION_ACCESS_VIOLATION:
        case EXCEPTION_ILLEGAL_INSTRUCTION:
        case EXCEPTION_PRIV_INSTRUCTION:
        case EXCEPTION_INT_DIVIDE_BY_ZERO:
        case EXCEPTION_STACK_OVERFLOW:
        case EXCEPTION_ARRAY_BOUNDS_EXCEEDED:
        case EXCEPTION_IN_PAGE_ERROR:
            return true;
        default:
            return false;
    }
}

// "Module+0xOFFSET" for an address (or the bare address outside any module).
void Where(uintptr_t a, char* out, size_t n) {
    HMODULE m = nullptr;
    if (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                           reinterpret_cast<LPCSTR>(a), &m) && m) {
        char path[MAX_PATH] = {};
        GetModuleFileNameA(m, path, MAX_PATH);
        const char* name = std::strrchr(path, '\\');
        std::snprintf(out, n, "%s+0x%llX", name ? name + 1 : path, static_cast<unsigned long long>(a - reinterpret_cast<uintptr_t>(m)));
    } else {
        std::snprintf(out, n, "%016llX (no module)", static_cast<unsigned long long>(a));
    }
}

bool InGame(uintptr_t a, uintptr_t base, uintptr_t end) { return a >= base && a < end; }

// Whether n bytes from p can be read (committed, readable, not a guard page, one region).
bool Readable(uintptr_t p, size_t n) {
    if (p < 0x10000) return false;
    MEMORY_BASIC_INFORMATION mbi = {};
    if (!VirtualQuery(reinterpret_cast<const void*>(p), &mbi, sizeof mbi) || mbi.State != MEM_COMMIT) return false;
    if (mbi.Protect & (PAGE_GUARD | PAGE_NOACCESS)) return false;
    if (!(mbi.Protect & (PAGE_READONLY | PAGE_READWRITE | PAGE_WRITECOPY | PAGE_EXECUTE_READ | PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY)))
        return false;
    return p + n <= reinterpret_cast<uintptr_t>(mbi.BaseAddress) + mbi.RegionSize;
}

// A word as text: "Module+0xOFFSET" when it points into a module (a vtable, a routine), else hex.
void Word(uintptr_t v, char* out, size_t n) {
    HMODULE m = nullptr;
    if (v >= 0x10000 && GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                                           reinterpret_cast<LPCSTR>(v), &m) && m) {
        Where(v, out, n);
        return;
    }
    std::snprintf(out, n, "%016llX", static_cast<unsigned long long>(v));
}

// "<words> at p" (empty when p is not readable memory).
std::string Words(uintptr_t p, int count) {
    if (!Readable(p, count * sizeof(uintptr_t))) return "";
    std::string text;
    for (int i = 0; i < count; ++i) {
        char w[96];
        Word(reinterpret_cast<const uintptr_t*>(p)[i], w, sizeof w);
        if (i) text += ' ';
        text += w;
    }
    return text;
}

// What the registers and the stack's first words point at: a game handle shows as (object, references, file id), an
// object as its vtable first. Game test of 2026-12-19: the crash at exe+0xBCB6B08 read through a handle whose record
// was not loaded, and only the handle's file id can say which record.
void Pointees(int n, const CONTEXT* c) {
    const struct { const char* name; DWORD64 v; } regs[] = {
        {"rax", c->Rax}, {"rbx", c->Rbx}, {"rcx", c->Rcx}, {"rdx", c->Rdx}, {"rsi", c->Rsi}, {"rdi", c->Rdi},
        {"rbp", c->Rbp}, {"r8", c->R8}, {"r9", c->R9}, {"r10", c->R10}, {"r11", c->R11}, {"r12", c->R12},
        {"r13", c->R13}, {"r14", c->R14}, {"r15", c->R15}};
    for (const auto& r : regs) {
        const std::string w = Words(r.v, kRegisterWords);
        if (!w.empty()) LOG("crash note %d: %s -> %s", n, r.name, w.c_str());
    }
    for (int i = 0; i < kStackSlots; ++i) {
        const uintptr_t at = c->Rsp + i * sizeof(uintptr_t);
        if (!Readable(at, sizeof(uintptr_t))) break;
        const uintptr_t v = *reinterpret_cast<const uintptr_t*>(at);
        char w[96];
        Word(v, w, sizeof w);
        const std::string inner = Words(v, kSlotWords);
        LOG("crash note %d: stack +0x%02X = %s%s%s", n, i * 8, w, inner.empty() ? "" : " -> ", inner.c_str());
    }
}

LONG CALLBACK Handler(EXCEPTION_POINTERS* ep) {
    if (t_inside) return EXCEPTION_CONTINUE_SEARCH;
    const ULONGLONG now = GetTickCount64();
    const ULONGLONG rebuild = g_armedUntil.load(), loading = g_loadingUntil.load();
    const bool inRebuild = rebuild && now <= rebuild, inLoading = loading && now <= loading;
    if (!inRebuild && !inLoading) return EXCEPTION_CONTINUE_SEARCH;
    const EXCEPTION_RECORD* er = ep->ExceptionRecord;
    if (!Watched(er->ExceptionCode)) return EXCEPTION_CONTINUE_SEARCH;
    const CONTEXT* c = ep->ContextRecord;
    if (er->ExceptionCode == EXCEPTION_ACCESS_VIOLATION && Guarded(c)) return EXCEPTION_CONTINUE_SEARCH;
    const char* what = inRebuild ? g_what : g_loadingWhat;
    char at[160];
    char touched[96] = "";
    if (er->ExceptionCode == EXCEPTION_ACCESS_VIOLATION && er->NumberParameters >= 2)
        std::snprintf(touched, sizeof touched, ", %s %016llX", er->ExceptionInformation[0] == 0 ? "reading" : er->ExceptionInformation[0] == 1 ? "writing" : "running",
                      static_cast<unsigned long long>(er->ExceptionInformation[1]));
    if (!Ours(c->Rip)) {
        if (g_others.fetch_add(1) >= kMaxOtherLines) return EXCEPTION_CONTINUE_SEARCH;
        t_inside = true;
        Where(c->Rip, at, sizeof at);
        LOG("crash note (%s): exception %08lX in another module, at %s%s (its own to handle; not noted)", what, er->ExceptionCode, at, touched);
        t_inside = false;
        return EXCEPTION_CONTINUE_SEARCH;
    }
    const int n = g_notes.fetch_add(1) + 1;
    if (n > kMaxNotes + kMaxShortNotes) return EXCEPTION_CONTINUE_SEARCH;
    t_inside = true;
    Where(c->Rip, at, sizeof at);
    LOG("crash note %d (%s): exception %08lX at %s%s, thread %lu (first chance: the game may still handle it)", n, what,
        er->ExceptionCode, at, touched, GetCurrentThreadId());
    if (n > kMaxNotes) {  // the first notes are in full; the rest one line each
        t_inside = false;
        return EXCEPTION_CONTINUE_SEARCH;
    }
    LOG("crash note %d: rax %016llX rbx %016llX rcx %016llX rdx %016llX rsi %016llX rdi %016llX", n, c->Rax, c->Rbx, c->Rcx, c->Rdx, c->Rsi, c->Rdi);
    LOG("crash note %d: rbp %016llX rsp %016llX r8 %016llX r9 %016llX r10 %016llX r11 %016llX", n, c->Rbp, c->Rsp, c->R8, c->R9, c->R10, c->R11);
    LOG("crash note %d: r12 %016llX r13 %016llX r14 %016llX r15 %016llX", n, c->R12, c->R13, c->R14, c->R15);
    Pointees(n, c);
    // The call chain, unwound with the modules' own unwind data (stops where there is none).
    CONTEXT ctx = *c;
    for (int i = 0; i < kMaxFrames && ctx.Rip; ++i) {
        char f[160];
        Where(ctx.Rip, f, sizeof f);
        LOG("crash note %d:   frame %d: %s", n, i, f);
        DWORD64 imageBase = 0;
        PRUNTIME_FUNCTION fn = RtlLookupFunctionEntry(ctx.Rip, &imageBase, nullptr);
        if (!fn) break;
        PVOID handlerData = nullptr;
        DWORD64 establisher = 0;
        RtlVirtualUnwind(UNW_FLAG_NHANDLER, imageBase, ctx.Rip, fn, &ctx, &handlerData, &establisher, nullptr);
    }
    // Return-address-like values on the stack that point into the game (the unwind data may be missing there).
    const uintptr_t base = g_gameBase, end = g_gameEnd;
    const uintptr_t* sp = reinterpret_cast<const uintptr_t*>(c->Rsp);
    MEMORY_BASIC_INFORMATION mbi = {};
    size_t words = 0;
    if (VirtualQuery(sp, &mbi, sizeof mbi))
        words = (reinterpret_cast<uintptr_t>(mbi.BaseAddress) + mbi.RegionSize - c->Rsp) / sizeof(uintptr_t);
    if (words > kStackWords) words = kStackWords;
    char line[1024] = "";
    size_t len = 0;
    int hits = 0;
    for (size_t i = 0; i < words && hits < kMaxStackHits; ++i) {
        if (!InGame(sp[i], base, end)) continue;
        len += std::snprintf(line + len, sizeof line - len, "%s+0x%llX", hits ? ", " : "", static_cast<unsigned long long>(sp[i] - base));
        ++hits;
        if (len >= sizeof line - 32) break;
    }
    LOG("crash note %d: game addresses on the stack: %s", n, hits ? line : "(none)");
    t_inside = false;
    return EXCEPTION_CONTINUE_SEARCH;  // only written down: the game goes on as it would
}

}  // namespace

void Install() {
    ImageRange(GetModuleHandleW(nullptr), g_gameBase, g_gameEnd);
    HMODULE self = nullptr;
    if (GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                           reinterpret_cast<LPCSTR>(&Handler), &self) && self)
        ImageRange(self, g_selfBase, g_selfEnd);
    if (!g_handler) g_handler = AddVectoredExceptionHandler(1, Handler);
    LOG("crash note: %s (watches the game while it starts or loads, and while it rebuilds the hero for a skin)",
        g_handler ? "ready" : "NOT installed");
    WatchLoading("the game's start and its first loading screen");
}

void Arm(const char* what) {
    std::snprintf(g_what, sizeof g_what, "%s", what);
    g_notes.store(0);
    g_others.store(0);
    g_armedUntil.store(GetTickCount64() + kArmedMs);
}

void Disarm() { g_armedUntil.store(0); }

void WatchLoading(const char* what) {
    std::snprintf(g_loadingWhat, sizeof g_loadingWhat, "%s", what);
    if (!g_armedUntil.load()) {  // a rebuild being watched keeps its count
        g_notes.store(0);
        g_others.store(0);
    }
    g_loadingUntil.store(kUntilDone);
}

void LoadingDone() {
    if (g_loadingUntil.load() == kUntilDone) g_loadingUntil.store(GetTickCount64() + kAfterLoadingMs);
}

}  // namespace crashnote
