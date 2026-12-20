#include "ppc_context.h"
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cstdint>
#include <vector>
#include <algorithm>
#include <cctype>
#include <string>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <memory>
#include <mutex>
#include <thread>
#include <unordered_map>
#include <vector>
#define NOMINMAX
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <intrin.h>

extern "C" uint64_t hle_timebase(void) {
    static LARGE_INTEGER freq = [] { LARGE_INTEGER f{}; QueryPerformanceFrequency(&f); return f; }();
    static LARGE_INTEGER start = [] { LARGE_INTEGER t{}; QueryPerformanceCounter(&t); return t; }();
    LARGE_INTEGER now{};
    QueryPerformanceCounter(&now);
    return (uint64_t)((double)(now.QuadPart - start.QuadPart) * (49875000.0 / (double)freq.QuadPart));
}

// ---------------------------------------------------------------------------
// HLE diagnostics: ring buffer of recent stub calls, aggregated by the crash
// handler in main.cpp -- tells us which no-op imports ran before a crash.
// ---------------------------------------------------------------------------
struct ThreadHleStats {
    unsigned long long calls = 0;
    const char* last = nullptr;
    const char* recent[16] = {};
    unsigned recent_pos = 0;
    unsigned long long nyield_calls = 0, nyield_ns = 0;
    unsigned long long kdelay_calls = 0, kdelay0_calls = 0, kdelay_ns = 0;
    unsigned long long wait1_calls = 0, wait1_block_calls = 0, wait1_block_ns = 0;
    unsigned long long waitm_calls = 0, waitm_block_calls = 0, waitm_block_ns = 0;
};
static thread_local ThreadHleStats tls_hle_stats;

static constexpr unsigned kHleHashSlots = 1024;
static const char* g_hle_ring[512];
static std::atomic<unsigned> g_hle_pos{0};
static std::atomic<const char*> g_hle_keys[kHleHashSlots];
static std::atomic<unsigned long long> g_hle_counts[kHleHashSlots];
static thread_local const char* tls_last_hle = nullptr;
void hle_note(const char* name) {
    tls_hle_stats.calls++;
    tls_hle_stats.last = name;
    tls_hle_stats.recent[tls_hle_stats.recent_pos++ & 15] = name;
    {
        unsigned h = (unsigned)((((uintptr_t)name) >> 4) & (kHleHashSlots - 1));
        const char* k = g_hle_keys[h].load(std::memory_order_relaxed);
        if (k == name) {
            g_hle_counts[h].fetch_add(1, std::memory_order_relaxed);
        } else if (!k) {
            const char* exp = nullptr;
            if (g_hle_keys[h].compare_exchange_strong(exp, name, std::memory_order_relaxed)) {
                g_hle_counts[h].fetch_add(1, std::memory_order_relaxed);
                unsigned pos = g_hle_pos.fetch_add(1, std::memory_order_relaxed);
                std::fprintf(stderr, "[HLEFIRST %u] %s\n", pos, name);
                std::fflush(stderr);
            }
        }
    }
    unsigned pos = g_hle_pos.fetch_add(1, std::memory_order_relaxed);
    g_hle_ring[pos & 511] = name;
}
unsigned hle_total() { return g_hle_pos.load(std::memory_order_relaxed); }
const char* hle_last_name() {
    unsigned pos = g_hle_pos.load(std::memory_order_relaxed);
    if (!pos) return "?";
    const char* n = g_hle_ring[(pos - 1) & 511];
    return n ? n : "?";
}
void hle_ring_hist() {
    unsigned pos = g_hle_pos.load(std::memory_order_relaxed);
    unsigned n = pos < 512 ? pos : 512;
    if (!n) return;
    const char* names[64];
    int counts[64];
    int distinct = 0;
    for (unsigned i = 0; i < n; i++) {
        const char* nm = g_hle_ring[(pos - 1 - i) & 511];
        if (!nm) continue;
        int k = 0;
        for (; k < distinct; k++) if (names[k] == nm) break;
        if (k == distinct && distinct < 64) { names[distinct] = nm; counts[distinct] = 0; distinct++; }
        if (k < distinct) counts[k]++;
    }
    std::fprintf(stderr, "          RING:");
    for (int k = 0; k < distinct; k++) std::fprintf(stderr, " %s=%d", names[k], counts[k]);
    std::fprintf(stderr, "\n");
}
void hle_dump() {
    unsigned total = g_hle_pos.load(std::memory_order_relaxed);
    unsigned n = total < 512 ? total : 512;
    unsigned start = total - n;
    std::fprintf(stderr, "HLE sequence (%u calls):\n", total);
    for (unsigned i = 0; i < n; i++) {
        if ((i & 7) == 0) std::fprintf(stderr, i ? "\n  " : "  ");
        std::fprintf(stderr, "%s ", g_hle_ring[(start + i) & 511]);
    }
    std::fprintf(stderr, "\n");
}

// ---------------------------------------------------------------------------
// Guest memory access. The guest (PowerPC) is big-endian, the host is not.
// ---------------------------------------------------------------------------
static inline uint32_t gr32(uint8_t* base, uint32_t addr) {
    uint32_t v; std::memcpy(&v, base + addr, 4); return _byteswap_ulong(v);
}
static inline void gw32(uint8_t* base, uint32_t addr, uint32_t v) {
    v = _byteswap_ulong(v); std::memcpy(base + addr, &v, 4);
}

// High-resolution relative sleep. std::this_thread::sleep_for uses the default
// 15.6 ms timer resolution on this system once the process is in the
// background, which turns 1 ms guest yields into 15 ms stalls. A waitable timer
// created with CREATE_WAITABLE_TIMER_HIGH_RESOLUTION wakes at ~1 ms accuracy
// regardless of the process timer resolution.
#ifndef CREATE_WAITABLE_TIMER_HIGH_RESOLUTION
#define CREATE_WAITABLE_TIMER_HIGH_RESOLUTION 0x00000002u
#endif
static void hle_sleep_us(uint64_t us) {
    if (us == 0) { SwitchToThread(); return; }
    static thread_local HANDLE timer = nullptr;
    if (!timer) {
        timer = CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
        if (!timer) timer = CreateWaitableTimerW(nullptr, FALSE, nullptr);
    }
    if (timer) {
        LARGE_INTEGER due;
        due.QuadPart = -(LONGLONG)(us * 10ull);
        if (SetWaitableTimer(timer, &due, 0, nullptr, nullptr, FALSE)) {
            WaitForSingleObject(timer, INFINITE);
            return;
        }
    }
    if (us >= 1000) std::this_thread::sleep_for(std::chrono::microseconds(us));
    else SwitchToThread();
}

// ---------------------------------------------------------------------------
// Guest heap. The whole 4 GB guest window is reserved by main.cpp and pages are
// committed on demand by the vectored handler, so "allocating" just means
// handing out an address range. Everything outside these bounds is the recomp
// image (0x82000000..), the function-pointer table and the guest stack/TLS.
// ---------------------------------------------------------------------------
static uint8_t* g_hle_base = nullptr;
// DPC dispatch (KeInitializeDpc / KeInsertQueueDpc). The guest D3D9 driver
// submits DMA command buffers through a DPC; the deferred routine signals the
// per-CPU GPU swap thread. Implemented further below with a guest thread state.
static void hle_dpc_queue(uint8_t* base, uint32_t dpc, uint32_t routine,
                          uint32_t context, uint32_t arg1, uint32_t arg2);
static void ce_commit_range(uint8_t* base, uint32_t addr, uint32_t len);

static const uint32_t HEAP_BASE = 0x40000000u;
static const uint32_t HEAP_END  = 0x60000000u; // 512 MB guest heap

struct GBlock { uint32_t base, size; };
static std::vector<GBlock> g_free_list;
static std::vector<GBlock> g_used_list;
static bool g_heap_ready = false;
static void heap_init_locked() {
    if (g_heap_ready) return;
    g_heap_ready = true;
    // Guest physical 0x02000000..0x06000000 belongs to the XEX image, function
    // table and stack/TLS window. Keep heap allocations out of the equivalent
    // heap range; gpu_phys_to_guest() then resolves those pages to 0x80000000+.
    g_free_list.push_back({ HEAP_BASE, 0x42000000u - HEAP_BASE });
    g_free_list.push_back({ 0x46000000u, HEAP_END - 0x46000000u });
}

static void coalesce(std::vector<GBlock>& v) {
    std::sort(v.begin(), v.end(), [](const GBlock& a, const GBlock& b) { return a.base < b.base; });
    for (size_t i = 1; i < v.size();) {
        if ((uint64_t)v[i - 1].base + v[i - 1].size >= v[i].base) {
            uint32_t end = std::max(v[i - 1].base + v[i - 1].size, v[i].base + v[i].size);
            v[i - 1].size = end - v[i - 1].base;
            v.erase(v.begin() + i);
        } else i++;
    }
}

// carve [addr, addr+size) out of the free list (used for honored fixed addresses)
static void carve_free(uint32_t addr, uint32_t size) {
    for (size_t i = 0; i < g_free_list.size();) {
        GBlock& f = g_free_list[i];
        uint64_t fEnd = (uint64_t)f.base + f.size;
        uint64_t aEnd = (uint64_t)addr + size;
        if (aEnd <= f.base || addr >= fEnd) { i++; continue; }
        if (addr > f.base && aEnd < fEnd) { // split
            GBlock tail = { (uint32_t)aEnd, (uint32_t)(fEnd - aEnd) };
            f.size = (uint32_t)(addr - f.base);
            g_free_list.insert(g_free_list.begin() + i + 1, tail);
            return;
        }
        if (addr <= f.base && aEnd >= fEnd) { g_free_list.erase(g_free_list.begin() + i); return; }
        if (addr <= f.base) { uint32_t old = f.base; f.base = (uint32_t)aEnd; f.size = (uint32_t)(fEnd - aEnd); (void)old; return; }
        f.size = (uint32_t)(addr - f.base); return; // tail kept
    }
}

static bool overlaps_used(uint32_t addr, uint32_t size) {
    uint64_t end = (uint64_t)addr + size;
    for (const GBlock& b : g_used_list)
        if (addr < (uint64_t)b.base + b.size && end > b.base) return true;
    return false;
}

// Bounded trace of allocator traffic: tells us what the guest asked for and
// which address it actually received (capped so a boot loop can't spam).
static unsigned g_heap_log_n = 0;
static std::recursive_mutex g_heap_mu;
static void heap_log(const char* what, uint32_t want, uint32_t size, uint32_t got) {
    if (g_heap_log_n++ >= 80) return;
    std::fprintf(stderr, "[HEAP] %-16s want=0x%08x size=0x%x -> 0x%08x\n", what, want, size, got);
    std::fflush(stderr);
}

static uint32_t heap_alloc(uint32_t size) {
    std::lock_guard<std::recursive_mutex> _lk(g_heap_mu);
    heap_init_locked();
    if (size == 0) size = 0x1000;
    size = (size + 0xFFFu) & ~0xFFFu;
    for (size_t i = 0; i < g_free_list.size(); i++) {
        if (g_free_list[i].size >= size) {
            uint32_t a = g_free_list[i].base;
            g_free_list[i].base += size;
            g_free_list[i].size -= size;
            if (g_free_list[i].size == 0) g_free_list.erase(g_free_list.begin() + i);
            g_used_list.push_back({ a, size });
            heap_log("first-fit", 0, size, a);
            if (a >= 0x40000000u && a < 0x40100000u) {
                static std::atomic<int> ln{0};
                if (ln.fetch_add(1) < 20) { std::fprintf(stderr, "[LOWALLOC] size=%x a=%08x\n", size, a); std::fflush(stderr); }
            }
            ce_commit_range(g_hle_base, a, size);
            if (g_hle_base) memset(g_hle_base + a, 0, size);
            return a;
        }
    }
    heap_log("first-fit", 0, size, 0);
    return 0; // STATUS_NO_MEMORY
}

// Page-granular first-fit allocation with a minimum alignment (MmAllocatePhysicalMemoryEx).
static uint32_t heap_alloc_aligned(uint32_t size, uint32_t align) {
    std::lock_guard<std::recursive_mutex> _lk(g_heap_mu);
    heap_init_locked();
    if (size == 0) size = 0x1000;
    size = (size + 0xFFFu) & ~0xFFFu;
    if (align < 0x1000u) align = 0x1000u;
    if (align & (align - 1u)) {
        uint32_t a = 0x1000u;
        while (a < align) a <<= 1;
        align = a;
    }
    if (align > 0x10000000u) align = 0x10000000u;
    for (size_t i = 0; i < g_free_list.size(); i++) {
        uint64_t fbase = g_free_list[i].base;
        uint64_t fend = fbase + g_free_list[i].size;
        uint64_t start = (fbase + align - 1) & ~(uint64_t)(align - 1);
        if (start + size <= fend) {
            GBlock blk{ (uint32_t)start, size };
            // remove the old block and re-add prefix/suffix
            g_free_list.erase(g_free_list.begin() + i);
            if (start > fbase) g_free_list.push_back({ (uint32_t)fbase, (uint32_t)(start - fbase) });
            if (start + size < fend) g_free_list.push_back({ (uint32_t)(start + size), (uint32_t)(fend - (start + size)) });
            coalesce(g_free_list);
            g_used_list.push_back(blk);
            heap_log("aligned", 0, size, blk.base);
            ce_commit_range(g_hle_base, blk.base, size);
            if (g_hle_base) memset(g_hle_base + blk.base, 0, size);
            return blk.base;
        }
    }
    heap_log("aligned", 0, size, 0);
    return 0;
}

// A non-NULL BaseAddress is a promise: NT returns the *same* address (MEM_RESERVE
// followed by MEM_COMMIT on a sub-range of that reservation is the classic
// pattern, and committing an already-committed range is a no-op). Handing out a
// different address here silently splits the guest's pool in two.
static bool honor_ok(uint32_t addr, uint32_t size) {
    if (!addr) return false;
    uint64_t end = (uint64_t)addr + size;
    if (end <= 0x80000000ull) return true;                          // below the recomp image
    if (addr >= 0x86000000ull && end <= 0x100000000ull) return true; // above image/func table/stack
    return false;
}

static uint32_t heap_alloc_at(uint32_t addr, uint32_t size) {
    std::lock_guard<std::recursive_mutex> _lk(g_heap_mu);
    heap_init_locked();
    if (!honor_ok(addr, size)) { heap_log("fixed-reject", addr, size, 0); return 0; }
    // Already ours (overlapping an earlier block) -> idempotent commit, keep it.
    bool fresh = !overlaps_used(addr, size);
    if (fresh) { carve_free(addr, size); g_used_list.push_back({ addr, size }); }
    heap_log("fixed", addr, size, addr);
    if (fresh) {
        ce_commit_range(g_hle_base, addr, size);
        if (g_hle_base) memset(g_hle_base + addr, 0, size);
    }
    return addr;
}

static void heap_free(uint32_t addr) {
    std::lock_guard<std::recursive_mutex> _lk(g_heap_mu);
    if (!addr) return;
    if (addr >= 0x40000000u && addr < 0x40100000u) {
        std::fprintf(stderr, "[LOWFREE] addr=%08x\n", addr); std::fflush(stderr);
    }
    for (size_t i = 0; i < g_used_list.size(); i++) {
        if (g_used_list[i].base == addr) {
            heap_log("free", addr, g_used_list[i].size, 0);
            g_free_list.push_back(g_used_list[i]);
            g_used_list.erase(g_used_list.begin() + i);
            coalesce(g_free_list);
            return;
        }
    }
}


// ===========================================================================
// Guest threads, synchronization objects, TLS (real host threads).
// ===========================================================================
static inline uint64_t gr64(uint8_t* base, uint32_t addr) {
    uint64_t hi = gr32(base, addr);
    uint64_t lo = gr32(base, addr + 4);
    return (hi << 32) | lo;
}
static inline void gw64(uint8_t* base, uint32_t addr, uint64_t v) {
    gw32(base, addr, (uint32_t)(v >> 32));
    gw32(base, addr + 4, (uint32_t)v);
}

enum class GKind { Event, Mutant, Semaphore, Thread };
struct GObj {
    GKind kind = GKind::Event;
    uint32_t guest_obj = 0;
    uint32_t handle = 0;
    uint32_t tid = 0;
    std::mutex m;
    std::condition_variable cv;
    bool signaled = false;      // event state / thread exited
    bool manual_reset = true;
    int32_t count = 0;          // mutant / semaphore count
    int32_t limit = 0;
    uint32_t owner_tid = 0;
    int32_t suspend_count = 0;
    bool exited = false;
    uint32_t exit_code = 0;
    uint32_t pcr = 0;
    uint8_t cpu = 0;            // guest CPU / hardware thread assigned (0..5)
    uint32_t host_tid = 0;
    std::atomic<uint32_t> last_job{0};
    ThreadHleStats* hle_stats = nullptr;
    PPCContext* ctx = nullptr;
};

struct ThreadLocalState {
    uint32_t tid = 0;
    uint32_t handle = 0;
    uint32_t guest_obj = 0;
    uint32_t pcr = 0;
    uint32_t last_job = 0;
    uint32_t tls[256];
    uint8_t* base = nullptr;
    GObj* self = nullptr;
    bool is_main = false;
    PPCContext* ctx = nullptr;
};
static thread_local ThreadLocalState* tls_cur = nullptr;
static std::mutex g_obj_mu;
static std::atomic<int> g_wait_log{0};
static std::atomic<uint64_t> dc_rel_sem{0}, dc_setev_sem{0}, dc_sig_sem{0}, dc_refr_sem{0}, dc_wait1_calls{0}, dc_wait1_block{0}, dc_sigwait_calls{0}, dc_sigwait_fast{0};
void hle_diag_counts() {
    std::fprintf(stderr, "          DIAG: relsem=%llu setevsem=%llu sigsem=%llu refrsem=%llu wait1=%llu blk=%llu sigwait=%llu fast=%llu\n",
        (unsigned long long)dc_rel_sem.load(), (unsigned long long)dc_setev_sem.load(),
        (unsigned long long)dc_sig_sem.load(), (unsigned long long)dc_refr_sem.load(),
        (unsigned long long)dc_wait1_calls.load(), (unsigned long long)dc_wait1_block.load(),
        (unsigned long long)dc_sigwait_calls.load(), (unsigned long long)dc_sigwait_fast.load());
    std::fprintf(stderr, "          HTOT:");
    for (unsigned i = 0; i < kHleHashSlots; i++) {
        const char* k = g_hle_keys[i].load(std::memory_order_relaxed);
        unsigned long long c = g_hle_counts[i].load(std::memory_order_relaxed);
        if (k && c) std::fprintf(stderr, " %s=%llu", k, c);
    }
    std::fprintf(stderr, "\n");
}
static std::vector<std::shared_ptr<GObj>> g_ce_threads;
static uint32_t g_ce_next_handle = 0x100;
static std::atomic<uint32_t> g_ce_next_tid{0x1000};
static std::atomic<uint64_t> g_tls_used{0};

// Lock-free read-mostly handle / native-pointer lookup tables. Objects are
// kept alive for the whole process (the title creates and closes objects
// constantly, and wait/mutex paths call these lookups millions of times).
static constexpr uint32_t kHandleSlots = 65536; // indexes handles < 0x40000
static std::atomic<GObj*> g_handle_fast[kHandleSlots];
static constexpr uint32_t kNativeSlots = 16384;
struct NativeSlot {
    std::atomic<uint32_t> key{0};
    std::atomic<GObj*> val{nullptr};
};
static NativeSlot g_native_slots[kNativeSlots];
static std::unordered_map<uint32_t, GObj*> g_ce_handles_slow;
static std::vector<std::unique_ptr<GObj>> g_obj_owner;

static inline uint32_t ce_native_hash(uint32_t p) {
    return (p * 2654435761u) >> (32 - 14);
}
static GObj* ce_handle_lookup_fast(uint32_t h) {
    uint32_t idx = h >> 2;
    if (idx < kHandleSlots) return g_handle_fast[idx].load(std::memory_order_acquire);
    return nullptr;
}
static GObj* ce_native_lookup_fast(uint32_t p) {
    if (!p) return nullptr;
    uint32_t i = ce_native_hash(p);
    for (uint32_t n = 0; n < kNativeSlots; n++) {
        uint32_t k = g_native_slots[i].key.load(std::memory_order_acquire);
        if (!k) return nullptr;
        if (k == p) return g_native_slots[i].val.load(std::memory_order_relaxed);
        i = (i + 1) & (kNativeSlots - 1);
    }
    return nullptr;
}
static bool ce_native_register_locked(uint32_t p, GObj* o) {
    if (!p) return false;
    uint32_t i = ce_native_hash(p);
    for (uint32_t n = 0; n < kNativeSlots; n++) {
        uint32_t k = g_native_slots[i].key.load(std::memory_order_relaxed);
        if (k == p) {
            g_native_slots[i].val.store(o, std::memory_order_relaxed);
            return true;
        }
        if (!k) {
            g_native_slots[i].val.store(o, std::memory_order_relaxed);
            g_native_slots[i].key.store(p, std::memory_order_release);
            return true;
        }
        i = (i + 1) & (kNativeSlots - 1);
    }
    return false;
}
static void ce_register_handle_locked(GObj* o) {
    uint32_t h = o->handle;
    uint32_t idx = h >> 2;
    if (idx < kHandleSlots) g_handle_fast[idx].store(o, std::memory_order_release);
    else g_ce_handles_slow[h] = o;
    if (o->guest_obj) ce_native_register_locked(o->guest_obj, o);
}
static void ce_unregister_handle(uint32_t h) {
    uint32_t idx = h >> 2;
    if (idx < kHandleSlots) g_handle_fast[idx].store(nullptr, std::memory_order_release);
    std::lock_guard<std::mutex> lk(g_obj_mu);
    g_ce_handles_slow.erase(h);
}

struct CsShard {
    std::mutex mu;
    std::unordered_map<uint32_t, std::unique_ptr<std::recursive_mutex>> map;
};
static CsShard g_cs_shards[64];
static thread_local uint32_t tls_cs_key = 0;
static thread_local std::recursive_mutex* tls_cs_ptr = nullptr;
static std::recursive_mutex& ce_cs_for(uint32_t addr) {
    if (addr == tls_cs_key && tls_cs_ptr) return *tls_cs_ptr;
    CsShard& sh = g_cs_shards[(addr >> 4) & 63];
    std::recursive_mutex* pm;
    {
        std::lock_guard<std::mutex> lk(sh.mu);
        auto& p = sh.map[addr];
        if (!p) p.reset(new std::recursive_mutex());
        pm = p.get();
    }
    tls_cs_key = addr;
    tls_cs_ptr = pm;
    return *pm;
}

static uint32_t ce_new_handle_locked() {
    uint32_t h = g_ce_next_handle;
    g_ce_next_handle += 4;
    return h;
}
static uint64_t ce_guest_time() {
    FILETIME ft;
    GetSystemTimeAsFileTime(&ft);
    return ((uint64_t)ft.dwHighDateTime << 32) | ft.dwLowDateTime;
}
static GObj* ce_obj_by_handle(uint32_t h) {
    if (GObj* o = ce_handle_lookup_fast(h)) return o;
    std::lock_guard<std::mutex> lk(g_obj_mu);
    auto it = g_ce_handles_slow.find(h);
    return it == g_ce_handles_slow.end() ? nullptr : it->second;
}
static GObj* ce_obj_by_native(uint32_t p) {
    if (GObj* o = ce_native_lookup_fast(p)) return o;
    return nullptr;
}

static bool ce_signaled_locked(const GObj& o) {
    switch (o.kind) {
        case GKind::Event: return o.signaled;
        case GKind::Mutant: return o.count > 0;
        case GKind::Semaphore: return o.count > 0;
        case GKind::Thread: return o.exited;
    }
    return true;
}
static void ce_consume_locked(GObj& o, uint32_t tid) {
    switch (o.kind) {
        case GKind::Event:
            if (!o.manual_reset) o.signaled = false;
            break;
        case GKind::Mutant:
            if (o.count > 0) { o.count--; o.owner_tid = tid; }
            break;
        case GKind::Semaphore:
            if (o.count > 0) o.count--;
            break;
        default: break;
    }
}
static uint32_t ce_cur_tid() { return tls_cur ? tls_cur->tid : 0; }

// Optional source instrumentation injected before a script is handed to
// lua_load. Used to trace TppSequence transitions to a host file.
extern "C" void hle_patch_lua_script(uint8_t* base, uint32_t name_ptr, uint32_t* pbuf, uint32_t* plen) {
    (void)base; (void)name_ptr; (void)pbuf; (void)plen;
}

extern "C" void hle_patch_lua_inplace(uint8_t* base, uint32_t buf, uint32_t len) {
    if (!base || !buf || len < 16) return;
    std::string s(reinterpret_cast<const char*>(base + buf), len);
    bool changed = false;
    auto replace_same_len = [&](const std::string& from, const std::string& to) {
        if (to.size() > from.size()) return;
        size_t pos = 0;
        while ((pos = s.find(from, pos)) != std::string::npos) {
            std::string rep = to;
            rep.resize(from.size(), ' ');
            s.replace(pos, from.size(), rep);
            pos += from.size();
            changed = true;
        }
    };
    replace_same_len("TppUiCommand.OpenBrightnessSetting()", "--");
    replace_same_len("not TppUiCommand.IsEndBrightnessSetting()", "false");
    if (changed) {
        memcpy(base + buf, s.data(), len);
        std::fprintf(stderr, "[LPATCH2] inplace patch applied len=%u\n", len);
        std::fflush(stderr);
    }
}

extern "C" void hle_patch_lua_text(uint8_t* base, uint32_t* pbuf, uint32_t* plen) {
    if (!base || !pbuf || !plen) return;
    uint32_t buf = *pbuf, len = *plen;
    if (!buf || len < 16 || len > 0x400000u) return;
    std::string s(reinterpret_cast<const char*>(base + buf), len);
    bool changed = false;
    auto replace_all = [&](const std::string& from, const std::string& to) {
        size_t pos = 0;
        while ((pos = s.find(from, pos)) != std::string::npos) {
            s.replace(pos, from.size(), to);
            pos += to.size();
            changed = true;
        }
    };
    replace_all("TppUiCommand.OpenBrightnessSetting()", "-- OpenBrightnessSetting()");
    replace_all("not TppUiCommand.IsEndBrightnessSetting()", "false");
    if (s.find("Seq_Demo_CheckDlc") != std::string::npos && s.find("Seq_Demo_ShowKonamiAndFoxLogo") != std::string::npos) {
        replace_all("Dlc.StartCheckingDlc()", "TppSequence.SetNextSequence(\"Seq_Demo_Init\")");
        replace_all("if Dlc.IsCheckingDlc() then", "if true then");
        replace_all("if TppUiCommand.IsCreatingEmblem() then", "if false then");
    }
    // (temporarily restored real IsCompleteLoading checks to observe ScriptBlock states)
    if (false && s.find("s10010_sequence.IsCompleteLoading") != std::string::npos) {
        replace_all("if cypr_mission_block and not cypr_mission_block.IsCompleteLoading() then", "if false then");
        replace_all("if TppCyprusBlockControl.IsCyprusLoading() then", "if false then");
    }
    if (!changed) return;
    if (s.find('\0') != std::string::npos) return;
    uint32_t nbuf = heap_alloc((uint32_t)s.size() + 1);
    if (!nbuf) return;
    memcpy(base + nbuf, s.data(), s.size());
    base[nbuf + s.size()] = 0;
    *pbuf = nbuf;
    *plen = (uint32_t)s.size();
    std::fprintf(stderr, "[LPATCH2] source patched len=%u -> %u\n", len, (unsigned)s.size());
    std::fflush(stderr);
}

// Guest DISPATCHER_HEADER layout (big-endian):
//   +0 u8 type (0=notification event, 1=synchronization event, 2=mutant,
//               5=semaphore, 6=thread), +1..3 flags, +4 u32 signal_state,
//   +8 wait list (unused by us).
static uint32_t ce_state_word_locked(const GObj& o) {
    switch (o.kind) {
        case GKind::Event: return o.signaled ? 1u : 0u;
        case GKind::Mutant: return o.count > 0 ? 1u : 0u;
        case GKind::Semaphore: return o.count > 0 ? (uint32_t)o.count : 0u;
        case GKind::Thread: return o.exited ? 1u : 0u;
    }
    return 0;
}
static void ce_store_state_locked(const GObj& o, uint8_t* base) {
    if (!base || !o.guest_obj || o.kind == GKind::Thread) return;
    gw32(base, o.guest_obj + 4, ce_state_word_locked(o));
}
static void ce_refresh_locked(GObj& o, uint8_t* base) {
    if (!base || !o.guest_obj || o.kind == GKind::Thread) return;
    uint32_t st = gr32(base, o.guest_obj + 4);
    switch (o.kind) {
        case GKind::Event: {
            bool s = st != 0;
            if (s != o.signaled) o.signaled = s;
            break;
        }
        case GKind::Mutant: {
            int32_t c = st ? 1 : 0;
            if (c != o.count) o.count = c;
            break;
        }
        case GKind::Semaphore: {
            int32_t c = (int32_t)st;
            if (c != o.count) {
                dc_refr_sem.fetch_add(1, std::memory_order_relaxed);
                static std::atomic<int> dn{0};
                if (dn.fetch_add(1) < 40) {
                    std::fprintf(stderr, "[SREFR] tid=%u h=%x g=%08x old=%d new=%d st=%x\n",
                        ce_cur_tid(), o.handle, o.guest_obj, o.count, c, st);
                    std::fflush(stderr);
                }
                o.count = c;
            }
            break;
        }
        default: break;
    }
}
static void ce_init_dispatch_header(const GObj& o, uint8_t* base, uint8_t type) {
    if (!base || !o.guest_obj) return;
    base[o.guest_obj + 0] = type;
    base[o.guest_obj + 1] = 0;
    base[o.guest_obj + 2] = 0;
    base[o.guest_obj + 3] = 0;
    gw32(base, o.guest_obj + 4, ce_state_word_locked(o));
    gw32(base, o.guest_obj + 8, o.guest_obj + 8);
    gw32(base, o.guest_obj + 12, o.guest_obj + 8);
}

// The XDK inlines KeInitializeEvent/KeInitializeMutant..., so the title passes
// raw embedded dispatcher structs to KeWait*/KeSetEvent/KeResetEvent without
// ever calling an initialization export. Bind such native addresses lazily,
// taking the initial type/state from the guest header on first use.
static GObj* ce_native_obj(uint8_t* base, uint32_t ptr, bool create) {
    if (!ptr) return nullptr;
    if (GObj* f = ce_native_lookup_fast(ptr)) return f;
    std::lock_guard<std::mutex> lk(g_obj_mu);
    if (GObj* f = ce_native_lookup_fast(ptr)) return f;
    if (!create) return nullptr;
    std::unique_ptr<GObj> up(new GObj());
    GObj* o = up.get();
    o->guest_obj = ptr;
    uint8_t t = base[ptr];
    uint32_t state = gr32(base, ptr + 4);
    switch (t) {
        case 0: o->kind = GKind::Event; o->manual_reset = true; o->signaled = state != 0; break;
        case 1: o->kind = GKind::Event; o->manual_reset = false; o->signaled = state != 0; break;
        case 2: o->kind = GKind::Mutant; o->count = state ? 1 : 0; o->limit = 1; break;
        case 5: o->kind = GKind::Semaphore; o->count = (int32_t)state; o->limit = 0x7fffffff; break;
        case 6: o->kind = GKind::Thread; o->exited = state != 0; o->signaled = o->exited; break;
        default: o->kind = GKind::Event; o->manual_reset = true; o->signaled = state != 0; break;
    }
    g_obj_owner.push_back(std::move(up));
    ce_native_register_locked(ptr, o);
    {
        static std::atomic<int> n{0};
        if (n.fetch_add(1) < 60) {
            std::fprintf(stderr, "[NAT] bind ptr=%08x type=%u state=%08x kind=%d manual=%d tid=%u\n",
                ptr, (unsigned)t, state, (int)o->kind, (int)o->manual_reset, ce_cur_tid());
            std::fflush(stderr);
        }
    }
    return o;
}

static uint32_t ce_timeout_ms(uint8_t* base, uint32_t timeout_ptr) {
    const uint32_t INF = 0xFFFFFFFFu;
    if (!timeout_ptr) return INF;
    uint64_t raw = gr64(base, timeout_ptr);
    if (raw == 0) return 0;
    int64_t v = (int64_t)raw;
    uint64_t ticks;
    if (v < 0) {
        ticks = (uint64_t)(-(v + 1)) + 1;
    } else {
        uint64_t now = ce_guest_time();
        if ((uint64_t)v <= now) return 0;
        ticks = (uint64_t)v - now;
    }
    uint64_t ms = (ticks + 9999) / 10000;
    if (ms > 0x7FFFFFFEu) ms = 0x7FFFFFFEu;
    return (uint32_t)ms;
}

static uint32_t ce_wait_one(GObj* o, uint32_t timeout_ms, uint8_t* base) {
    dc_wait1_calls.fetch_add(1, std::memory_order_relaxed);
    tls_hle_stats.wait1_calls++;
    auto w0 = std::chrono::steady_clock::now();
    bool wblocked = false;
    uint32_t tid = ce_cur_tid();
    std::unique_lock<std::mutex> lk(o->m);
    auto pred = [&] {
        ce_refresh_locked(*o, base);
        return ce_signaled_locked(*o);
    };
    if (timeout_ms == 0xFFFFFFFFu) {
        bool logged = false;
        while (!pred()) {
            wblocked = true;
            dc_wait1_block.fetch_add(1, std::memory_order_relaxed);
            if (!logged && g_wait_log.fetch_add(1) < 250) {
                logged = true;
                std::fprintf(stderr, "[WAIT1] tid=%u h=%x g=%08x kind=%d manual=%d timeout=INF\n",
                    tid, o->handle, o->guest_obj, (int)o->kind, (int)o->manual_reset);
                std::fflush(stderr);
            } else logged = true;
            o->cv.wait_for(lk, std::chrono::milliseconds(5));
        }
    } else if (timeout_ms == 0) {
        if (!pred()) return 0x102; // STATUS_TIMEOUT
    } else {
        auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
        bool logged = false;
        for (;;) {
            if (pred()) break;
            auto now = std::chrono::steady_clock::now();
            if (now >= deadline) return 0x102;
            if (!logged && g_wait_log.fetch_add(1) < 250) {
                logged = true;
                std::fprintf(stderr, "[WAIT1] tid=%u h=%x g=%08x kind=%d manual=%d timeout=%u\n",
                    tid, o->handle, o->guest_obj, (int)o->kind, (int)o->manual_reset, timeout_ms);
                std::fflush(stderr);
            } else logged = true;
            auto slice = std::min(deadline, now + std::chrono::milliseconds(5));
            o->cv.wait_until(lk, slice);
        }
    }
    ce_consume_locked(*o, tid);
    ce_store_state_locked(*o, base);
    if (wblocked) {
        tls_hle_stats.wait1_block_calls++;
        tls_hle_stats.wait1_block_ns += (unsigned long long)std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - w0).count();
    }
    return 0;
}

static uint32_t ce_wait_multi(const std::vector<GObj*>& objs, bool any, uint32_t timeout_ms, uint8_t* base) {
    tls_hle_stats.waitm_calls++;
    auto wm0 = std::chrono::steady_clock::now();
    bool wmblocked = false;
    uint32_t tid = ce_cur_tid();
    std::vector<GObj*> order;
    order.reserve(objs.size());
    for (auto* o : objs) order.push_back(o);
    std::sort(order.begin(), order.end());
    order.erase(std::unique(order.begin(), order.end()), order.end());
    auto try_once = [&]() -> int {
        for (auto* p : order) p->m.lock();
        for (auto* p : order) ce_refresh_locked(*p, base);
        int result = -1;
        if (!any) {
            bool all = true;
            for (auto& o : objs) if (!ce_signaled_locked(*o)) { all = false; break; }
            if (all) {
                for (auto& o : objs) { ce_consume_locked(*o, tid); ce_store_state_locked(*o, base); }
                result = 0;
            }
        } else {
            for (size_t i = 0; i < objs.size(); i++) {
                if (ce_signaled_locked(*objs[i])) {
                    ce_consume_locked(*objs[i], tid);
                    ce_store_state_locked(*objs[i], base);
                    result = (int)i;
                    break;
                }
            }
        }
        for (auto it = order.rbegin(); it != order.rend(); ++it) (*it)->m.unlock();
        return result;
    };
    auto start = std::chrono::steady_clock::now();
    bool logged = false;
    for (;;) {
        int r = try_once();
        if (r >= 0) {
            if (wmblocked) {
                tls_hle_stats.waitm_block_calls++;
                tls_hle_stats.waitm_block_ns += (unsigned long long)std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - wm0).count();
            }
            return (uint32_t)r;
        }
        if (timeout_ms == 0) return 0x102;
        wmblocked = true;
        if (!logged) {
            logged = true;
            if (g_wait_log.fetch_add(1) < 250) {
                std::fprintf(stderr, "[WAITM] tid=%u n=%zu any=%d timeout=%u objs=", tid, objs.size(), (int)any, timeout_ms);
                for (auto& o : objs)
                    std::fprintf(stderr, "%x/%08x/k%d/m%d ", o->handle, o->guest_obj, (int)o->kind, (int)o->manual_reset);
                std::fprintf(stderr, "\n");
                std::fflush(stderr);
            }
        }
        if (timeout_ms != 0xFFFFFFFFu) {
            if (std::chrono::steady_clock::now() - start >= std::chrono::milliseconds(timeout_ms))
                return 0x102;
        }
        hle_sleep_us(1000);
    }
}

static GObj* ce_make_obj(GKind kind, int32_t count, int32_t limit) {
    std::unique_ptr<GObj> up(new GObj());
    GObj* o = up.get();
    o->kind = kind;
    o->count = count;
    o->limit = limit;
    uint32_t gobj = heap_alloc(0x100);
    o->guest_obj = gobj;
    {
        std::lock_guard<std::mutex> lk(g_obj_mu);
        o->handle = ce_new_handle_locked();
        g_obj_owner.push_back(std::move(up));
        ce_register_handle_locked(o);
        static std::atomic<int> n{0};
        if (n.fetch_add(1) < 200) {
            std::fprintf(stderr, "[OBJ] new h=%x g=%08x kind=%d count=%d limit=%d tid=%u\n",
                o->handle, gobj, (int)kind, count, limit, ce_cur_tid());
            std::fflush(stderr);
        }
    }
    return o;
}

struct ThreadStartArgs {
    uint8_t* base;
    std::shared_ptr<GObj> th;
    uint32_t startup, start_addr, start_ctx;
    uint32_t pcr, kth, stack_base, stack_size, tid;
};

static void ce_guest_thread_main(ThreadStartArgs* a) {
    auto th = a->th;
    ThreadLocalState st{};
    st.tid = a->tid;
    st.handle = th->handle;
    st.guest_obj = th->guest_obj;
    st.pcr = a->pcr;
    st.base = a->base;
    th->host_tid = GetCurrentThreadId();
    st.self = th.get();
    tls_cur = &st;
    th->hle_stats = &tls_hle_stats;
    std::fprintf(stderr, "[THREAD] start tid=%u gobj=%08x h=%x startup=%08x start=%08x susp=%d\n", a->tid, th->guest_obj, th->handle, a->startup, a->start_addr, th->suspend_count); std::fflush(stderr);
    {
        std::unique_lock<std::mutex> lk(th->m);
        th->cv.wait(lk, [&] { return th->suspend_count <= 0; });
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(5));
    PPCContext* tctx = new PPCContext{};
    st.ctx = tctx;
    th->ctx = tctx;
    tctx->r1.u64 = ((uint64_t)(a->stack_base + a->stack_size - 0x100)) & ~0xFULL;
    tctx->r13.u64 = a->pcr;
    tctx->lr = 0;
    tctx->r3.u64 = a->start_addr;
    tctx->r4.u64 = a->start_ctx;
    uint8_t* base = a->base;
    if (a->startup) {
        PPCFunc* fn = PPC_LOOKUP_FUNC(base, a->startup);
        if (fn) fn(*tctx, base);
        else std::fprintf(stderr, "[ExCreateThread] startup %08x missing from func table\n", a->startup);
    } else {
        tctx->r3.u64 = a->start_ctx;
        PPCFunc* fn = PPC_LOOKUP_FUNC(base, a->start_addr);
        if (fn) fn(*tctx, base);
        else std::fprintf(stderr, "[ExCreateThread] start %08x missing from func table\n", a->start_addr);
    }
    {
        std::lock_guard<std::mutex> lk(th->m);
        th->exited = true;
        th->signaled = true;
    }
    std::fprintf(stderr, "[THREAD] exit tid=%u gobj=%08x h=%x\n", a->tid, th->guest_obj, th->handle); std::fflush(stderr);
    th->cv.notify_all();
    tls_cur = nullptr;
    delete tctx;
    delete a;
}


// ===========================================================================
// Guest filesystem: maps Xbox paths (game:, d:, \Device\...) to the extracted
// game directory on the host.
// ===========================================================================
static inline uint16_t gr16(uint8_t* base, uint32_t addr) {
    return (uint16_t)((base[addr] << 8) | base[addr + 1]);
}
static inline void gw16(uint8_t* base, uint32_t addr, uint16_t v) {
    base[addr] = (uint8_t)(v >> 8);
    base[addr + 1] = (uint8_t)(v & 0xFF);
}

// Kernel-mode file I/O (ReadFile/WriteFile) cannot fault pages into the reserved
// 4GB guest window the way user-mode accesses (handled by the VEH) can. Commit
// the touched pages before handing a guest buffer to the Windows kernel.
static void ce_commit_range(uint8_t* base, uint32_t addr, uint32_t len) {
    if (!len) return;
    uint64_t start = (uint64_t)(uintptr_t)(base + addr) & ~0xFFFULL;
    uint64_t end = (uint64_t)(uintptr_t)(base + addr) + len;
    uint64_t a = start;
    while (a < end) {
        MEMORY_BASIC_INFORMATION mbi{};
        if (VirtualQuery((void*)(uintptr_t)a, &mbi, sizeof(mbi)) && mbi.State == MEM_COMMIT) {
            uint64_t next = (uint64_t)(uintptr_t)mbi.BaseAddress + mbi.RegionSize;
            if (next <= a) break;
            a = next;
            continue;
        }
        VirtualAlloc((void*)(uintptr_t)a, 0x1000, MEM_COMMIT, PAGE_READWRITE);
        a += 0x1000;
    }
}

struct StfsEntry {
    std::string full_lower;
    std::string name;
    bool is_dir = false;
    uint32_t start_block = 0;
    uint64_t size = 0;
};

struct StfsMount {
    std::string root_key;   // lowercase, includes ':' e.g. "tppdata1:"
    std::string pkg_path;   // host path of STFS package file
    uint32_t base = 0xB000; // offset of STFS block 0 (before block index formula)
    std::vector<StfsEntry> entries;
    std::unordered_map<std::string, int> by_path;
    bool valid = false;
};

static std::mutex g_stfs_mu;
static std::unordered_map<std::string, std::shared_ptr<StfsMount>> g_stfs_mounts;

// Writable content mounts created by XamContentCreateEx (e.g. "save:").
static std::mutex g_content_mu;
static std::unordered_map<std::string, std::string> g_content_dirs;

static std::string ce_read_cstr(uint8_t* base, uint32_t addr, size_t max_len = 128) {
    std::string s;
    if (!addr) return s;
    for (size_t i = 0; i < max_len; i++) {
        char c = (char)base[addr + i];
        if (!c) break;
        s.push_back(c);
    }
    return s;
}
static bool ce_mkdirs(const std::string& path) {
    if (path.empty()) return false;
    DWORD a = GetFileAttributesA(path.c_str());
    if (a != INVALID_FILE_ATTRIBUTES) return (a & FILE_ATTRIBUTE_DIRECTORY) != 0;
    size_t pos = path.find_last_of("\\/");
    if (pos != std::string::npos && pos > 2) {
        if (!ce_mkdirs(path.substr(0, pos))) return false;
    }
    if (CreateDirectoryA(path.c_str(), nullptr)) return true;
    return GetLastError() == ERROR_ALREADY_EXISTS;
}
static bool ce_remove_tree(const std::string& path) {
    DWORD attr = GetFileAttributesA(path.c_str());
    if (attr == INVALID_FILE_ATTRIBUTES) return true;
    if (!(attr & FILE_ATTRIBUTE_DIRECTORY)) {
        SetFileAttributesA(path.c_str(), FILE_ATTRIBUTE_NORMAL);
        return DeleteFileA(path.c_str()) != 0;
    }
    std::string pat = path + "\\*";
    WIN32_FIND_DATAA fd{};
    HANDLE h = FindFirstFileA(pat.c_str(), &fd);
    if (h != INVALID_HANDLE_VALUE) {
        do {
            if (std::strcmp(fd.cFileName, ".") == 0 || std::strcmp(fd.cFileName, "..") == 0) continue;
            ce_remove_tree(path + "\\" + fd.cFileName);
        } while (FindNextFileA(h, &fd));
        FindClose(h);
    }
    SetFileAttributesA(path.c_str(), FILE_ATTRIBUTE_NORMAL);
    return RemoveDirectoryA(path.c_str()) != 0;
}

struct GFile {
    HANDLE h = INVALID_HANDLE_VALUE;
    std::string host_path;
    uint64_t pos = 0;
    bool writable = false;
    bool is_stfs = false;
    std::shared_ptr<StfsMount> stfs;
    StfsEntry stfs_entry;
    std::mutex m;
};
static std::mutex g_fs_mu;
static std::unordered_map<uint32_t, std::shared_ptr<GFile>> g_files;
static std::atomic<uint32_t> g_next_file_handle{0x40000};
static std::atomic<int> g_fs_log_n{0};

static std::string ce_game_root() {
    const char* env = std::getenv("MGS5_GAME_ROOT");
    if (env && *env) return std::string(env);
    return std::string("G:\\pro\\recomp\\game\\Metal Gear Solid V The Phantom Pain\\Metal Gear Solid V The Phantom Pain");
}

static std::string ce_lower(std::string v) {
    for (char& c : v) c = (char)std::tolower((unsigned char)c);
    return v;
}

// Translate an X_OBJECT_ATTRIBUTES (root_directory@0, name_ptr@4 -> X_ANSI_STRING) to a host path.
static uint32_t ce_win32_to_nt(uint32_t err);

static uint32_t ce_be32(const uint8_t* p) {
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3];
}

static bool ce_stfs_ft_looks_valid(const uint8_t* ft) {
    for (int i = 0; i < 64; i++) {
        const uint8_t* e = ft + i * 64;
        bool allzero = true;
        for (int j = 0; j < 64; j++) if (e[j]) { allzero = false; break; }
        if (allzero) return i > 0;
        uint8_t flags = e[0x28];
        unsigned nlen = flags & 0x3f;
        if (nlen == 0 || nlen > 0x28) return false;
        for (unsigned j = 0; j < nlen; j++) if (!(e[j] >= 32 && e[j] < 127)) return false;
        if (e[nlen] != 0 && nlen < 0x28) { /* allow non-NUL exactly at nlen? usually NUL */ }
    }
    return true;
}

static std::shared_ptr<StfsMount> ce_stfs_load(const std::string& root_key, const std::string& pkg_path) {
    HANDLE h = CreateFileA(pkg_path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                           nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return nullptr;
    uint8_t hdr[0x4000];
    DWORD rd = 0;
    if (!ReadFile(h, hdr, sizeof(hdr), &rd, nullptr) || rd < 0x400) { CloseHandle(h); return nullptr; }
    if (memcmp(hdr, "PIRS", 4) != 0 && memcmp(hdr, "LIVE", 4) != 0 && memcmp(hdr, "CON ", 4) != 0) {
        CloseHandle(h); return nullptr;
    }
    uint32_t hsize = ce_be32(hdr + 0x340);
    uint32_t base = (hsize + 0xFFF) & 0xF000u;
    if (base < 0x1000 || base > 0x20000) base = 0xB000;

    uint8_t ft[0x1000];
    uint32_t ft_off = 0;
    const uint32_t cands[3] = { 0xC000u, base + 0x1000u, base };
    bool got_ft = false;
    for (uint32_t cand : cands) {
        LARGE_INTEGER li{}; li.QuadPart = cand;
        if (!SetFilePointerEx(h, li, nullptr, FILE_BEGIN)) continue;
        if (!ReadFile(h, ft, sizeof(ft), &rd, nullptr) || rd < (DWORD)sizeof(ft)) continue;
        if (ce_stfs_ft_looks_valid(ft)) { ft_off = cand; got_ft = true; break; }
    }
    if (!got_ft) { CloseHandle(h); return nullptr; }
    (void)ft_off;

    auto m = std::make_shared<StfsMount>();
    m->root_key = root_key;
    m->pkg_path = pkg_path;
    m->base = base;
    for (int i = 0; i < 64; i++) {
        const uint8_t* e = ft + i * 64;
        bool allzero = true;
        for (int j = 0; j < 64; j++) if (e[j]) { allzero = false; break; }
        if (allzero) break;
        uint8_t flags = e[0x28];
        unsigned nlen = flags & 0x3f;
        std::string name(reinterpret_cast<const char*>(e), nlen);
        bool is_dir = (flags & 0x80) != 0;
        uint32_t blocks = (uint32_t)e[0x29] | ((uint32_t)e[0x2a] << 8) | ((uint32_t)e[0x2b] << 16);
        (void)blocks;
        uint32_t start = (uint32_t)e[0x2f] | ((uint32_t)e[0x30] << 8) | ((uint32_t)e[0x31] << 16);
        int16_t pathind = (int16_t)(((uint16_t)e[0x32] << 8) | e[0x33]);
        uint32_t size = ce_be32(e + 0x34);
        StfsEntry ent;
        ent.name = name;
        ent.is_dir = is_dir;
        ent.start_block = start;
        ent.size = size;
        std::string full;
        if (pathind >= 0 && (size_t)pathind < m->entries.size()) full = m->entries[pathind].full_lower;
        std::string lower_name = name;
        for (char& c : lower_name) c = (char)std::tolower((unsigned char)c);
        full += full.empty() ? "" : "\\";
        full += lower_name;
        ent.full_lower = full;
        m->by_path[full] = (int)m->entries.size();
        m->entries.push_back(ent);
    }
    m->valid = m->entries.size() > 0;
    CloseHandle(h);
    if (!m->valid) return nullptr;
    return m;
}

static bool ce_stfs_pread(GFile& f, uint64_t off, uint8_t* dst, uint32_t len, uint32_t& got, uint32_t& status) {
    got = 0;
    status = 0;
    if (!f.is_stfs || !f.stfs) { status = 0xC0000001u; return false; }
    if (f.stfs_entry.is_dir) { status = 0xC00000BAu; return false; }
    const uint64_t fsize = f.stfs_entry.size;
    if (off >= fsize) {
        status = 0xC0000011u; // STATUS_END_OF_FILE
        return false;
    }
    if (len > fsize - off) len = (uint32_t)(fsize - off);
    uint64_t cur = off;
    uint32_t remaining = len;
    while (remaining > 0) {
        uint64_t x = (uint64_t)f.stfs_entry.start_block + (cur >> 12);
        uint32_t inblk = (uint32_t)(cur & 0xFFF);
        // Contiguous run end (logical data block number, exclusive).
        uint64_t run_end = (x < 0xAA) ? 0xAA : ((x / 0xAA) + 1) * 0xAA;
        if (run_end <= x) run_end = x + 0xAA;
        uint64_t chunk_to_boundary = (run_end - x) * 4096ull - inblk;
        uint32_t chunk = remaining;
        if ((uint64_t)chunk > chunk_to_boundary) chunk = (uint32_t)chunk_to_boundary;
        uint64_t R = x + (x + 0xAA) / 0xAA;
        if (x >= 0xAA) R += (x + 0x70E4) / 0x70E4;
        if (x >= 0x70E4) R += (x + 0x4AF768) / 0x4AF768;
        uint64_t raw = (uint64_t)f.stfs->base + (R << 12) + inblk;
        LARGE_INTEGER li{}; li.QuadPart = (LONGLONG)raw;
        if (!SetFilePointerEx(f.h, li, nullptr, FILE_BEGIN)) {
            DWORD e = GetLastError();
            status = ce_win32_to_nt(e);
            return false;
        }
        DWORD rd = 0;
        if (!ReadFile(f.h, dst + got, chunk, &rd, nullptr) || rd != chunk) {
            DWORD e = GetLastError();
            status = rd ? 0xC0000001u : ce_win32_to_nt(e);
            got += (uint32_t)rd;
            return false;
        }
        got += chunk;
        cur += chunk;
        remaining -= chunk;
    }
    return true;
}

struct FsPathRes {
    uint32_t status = 0;
    std::string host;
    bool is_stfs = false;
    bool is_dir = false;
    std::shared_ptr<StfsMount> mount;
    StfsEntry entry;
};

static FsPathRes ce_resolve_guest(uint8_t* base, uint32_t oa) {
    FsPathRes r;
    if (!oa) { r.status = 0xC000000Du; return r; }
    uint32_t root = gr32(base, oa + 0);
    uint32_t strp = gr32(base, oa + 4);
    if (!strp) { r.status = 0xC000000Du; return r; }
    uint16_t len = gr16(base, strp + 0);
    uint32_t buf = gr32(base, strp + 4);
    if (!buf && len) { r.status = 0xC000000Du; return r; }
    if (len > 1024) { r.status = 0xC000000Du; return r; }
    std::string p;
    p.resize(len);
    for (unsigned i = 0; i < len; i++) p[i] = (char)base[buf + i];
    { static std::atomic<int> n{0};
      if (p.find(':') != std::string::npos || p.find("Scripts") != std::string::npos ||
          p.find("31c") != std::string::npos || p.empty()) {
        if (n.fetch_add(1) < 400) {
          std::fprintf(stderr, "[FSPATH] root=%08x raw='%s'\n", root, p.c_str());
          std::fflush(stderr);
        }
      } }
    for (char& c : p) if (c == '/') c = '\\';
    std::string low = ce_lower(p);
    auto strip = [&](const char* pref) -> bool {
        size_t l = std::strlen(pref);
        if (low.rfind(pref, 0) == 0) {
            p = p.substr(l);
            low = low.substr(l);
            return true;
        }
        return false;
    };
    auto try_mount = [&](const std::string& cand) -> bool {
        std::string lc = ce_lower(cand);
        size_t slash = lc.find('\\');
        std::string key = (slash == std::string::npos) ? lc : lc.substr(0, slash);
        if (key.empty()) return false;
        std::shared_ptr<StfsMount> m;
        {
            std::lock_guard<std::mutex> lk(g_stfs_mu);
            auto it = g_stfs_mounts.find(key);
            if (it != g_stfs_mounts.end()) m = it->second;
        }
        if (!m) return false;
        std::string rel = (slash == std::string::npos) ? std::string() : cand.substr(slash + 1);
        while (!rel.empty() && rel[0] == '\\') rel.erase(rel.begin());
        for (char& c : rel) c = (char)std::tolower((unsigned char)c);
        while (!rel.empty() && (rel.back() == '\\' || rel.back() == '/')) rel.pop_back();
        r.is_stfs = true;
        r.mount = m;
        if (rel.empty()) {
            r.is_dir = true;
            r.status = 0;
            r.entry = StfsEntry{};
            r.entry.is_dir = true;
            return true;
        }
        auto it = m->by_path.find(rel);
        if (it == m->by_path.end()) {
            r.status = 0xC0000034u;
            return true;
        }
        r.entry = m->entries[it->second];
        r.is_dir = r.entry.is_dir;
        r.status = 0;
        return true;
    };
    auto try_content_dir = [&](const std::string& cand) -> bool {
        std::string lc = ce_lower(cand);
        size_t sep = lc.find('\\');
        std::string drive = (sep == std::string::npos) ? lc : lc.substr(0, sep);
        if (drive.empty() || drive.back() != ':') return false;
        std::string root;
        {
            std::lock_guard<std::mutex> lk(g_content_mu);
            auto it = g_content_dirs.find(drive);
            if (it == g_content_dirs.end()) return false;
            root = it->second;
        }
        std::string rel = (sep == std::string::npos) ? std::string() : cand.substr(sep + 1);
        while (!rel.empty() && (rel[0] == '\\' || rel[0] == '/')) rel.erase(rel.begin());
        if (rel.find(':') != std::string::npos) return false;
        r.host = root;
        if (!rel.empty()) { r.host += '\\'; r.host += rel; }
        r.is_stfs = false;
        r.is_dir = false;
        r.status = 0;
        return true;
    };
    if (try_mount(p)) return r;
    if (try_content_dir(p)) return r;
    bool rooted = false;
    if (strip("\\??\\")) {
        rooted = true;
        if (try_mount(p)) return r;
        if (try_content_dir(p)) return r;
    }
    if (!rooted) {
        if (strip("game:") || strip("d:") || strip("xex:") ||
            strip("\\device\\cdrom0\\") ||
            strip("\\device\\harddisk0\\partition1\\") ||
            strip("\\device\\harddisk0\\partition0\\") ||
            strip("\\systemroot\\")) {
            rooted = true;
        }
    }
    // Unknown drive letters / devices.
    if (!low.empty()) {
        size_t slash = low.find('\\');
        std::string first = (slash == std::string::npos) ? low : low.substr(0, slash);
        if (first.find(':') != std::string::npos) {
            r.status = 0xC0000033u;
            return r;
        }
    }
    while (!p.empty() && p[0] == '\\') p.erase(p.begin());
    std::string rel;
    for (size_t i = 0; i < p.size();) {
        size_t j = p.find('\\', i);
        if (j == std::string::npos) j = p.size();
        std::string comp = p.substr(i, j - i);
        if (!comp.empty()) {
            std::string lc = ce_lower(comp);
            if (lc == ".") {
            } else if (lc == "..") {
                r.status = 0xC0000033u;
                return r;
            } else {
                if (comp.find(':') != std::string::npos) { r.status = 0xC0000033u; return r; }
                if (!rel.empty()) rel += '\\';
                rel += comp;
            }
        }
        i = j + 1;
    }
    std::string rootdir = ce_game_root();
    r.host = rootdir;
    if (!rel.empty()) { r.host += '\\'; r.host += rel; }
    r.status = 0;
    return r;
}

static uint32_t ce_win32_to_nt(uint32_t err) {
    switch (err) {
        case ERROR_SUCCESS: return 0;
        case ERROR_FILE_NOT_FOUND:
        case ERROR_PATH_NOT_FOUND: return 0xC0000034u; // STATUS_OBJECT_NAME_NOT_FOUND
        case ERROR_ACCESS_DENIED: return 0xC0000022u; // STATUS_ACCESS_DENIED
        case ERROR_ALREADY_EXISTS:
        case ERROR_FILE_EXISTS: return 0xC0000035u; // STATUS_OBJECT_NAME_COLLISION
        case ERROR_INVALID_NAME: return 0xC0000033u; // STATUS_OBJECT_NAME_INVALID
        case ERROR_DIRECTORY: return 0xC0000103u; // STATUS_NOT_A_DIRECTORY
        case ERROR_INVALID_HANDLE: return 0xC0000008u;
        case ERROR_NOT_SAME_DEVICE: return 0xC00000D4u;
        case ERROR_DISK_FULL: return 0xC000007Fu;
        case ERROR_DIR_NOT_EMPTY: return 0xC0000101u;
        case ERROR_WRITE_PROTECT: return 0xC00000A2u;
        case ERROR_SHARING_VIOLATION: return 0xC0000043u;
        default: return 0xC0000001u;
    }
}

struct FsOpenResult {
    uint32_t status = 0;
    uint32_t handle = 0;
    uint32_t action = 0;
    std::string host;
};

static std::shared_ptr<GFile> ce_file_by_handle(uint32_t h) {
    std::lock_guard<std::mutex> lk(g_fs_mu);
    auto it = g_files.find(h);
    return it == g_files.end() ? nullptr : it->second;
}

static FsOpenResult ce_fs_open(uint8_t* base, uint32_t oa, uint32_t desired_access,
                               uint32_t disposition, uint32_t create_options) {
    FsOpenResult r;
    FsPathRes pr = ce_resolve_guest(base, oa);
    if (pr.status != 0) { r.status = pr.status; return r; }
    if (pr.is_stfs) {
        auto f = std::make_shared<GFile>();
        f->is_stfs = true;
        f->stfs = pr.mount;
        f->stfs_entry = pr.entry;
        f->pos = 0;
        f->writable = false;
        f->host_path = std::string("<stfs:") + pr.mount->root_key + "\\" + pr.entry.full_lower + ">";
        r.host = f->host_path;
        if (!pr.is_dir) {
            HANDLE ph = CreateFileA(pr.mount->pkg_path.c_str(), GENERIC_READ,
                                    FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                                    nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
            if (ph == INVALID_HANDLE_VALUE) { r.status = ce_win32_to_nt(GetLastError()); return r; }
            f->h = ph;
        }
        uint32_t handle = g_next_file_handle.fetch_add(4);
        {
            std::lock_guard<std::mutex> lk(g_fs_mu);
            g_files[handle] = f;
        }
        r.status = 0;
        r.handle = handle;
        r.action = 1;
        return r;
    }
    r.host = pr.host;
    bool want_dir = (create_options & 0x00000001u) != 0; // FILE_DIRECTORY_FILE
    DWORD fattrs = GetFileAttributesA(r.host.c_str());
    bool existed = (fattrs != INVALID_FILE_ATTRIBUTES);
    if (existed && (fattrs & FILE_ATTRIBUTE_DIRECTORY) &&
        (create_options & 0x00000040u)) { // FILE_NON_DIRECTORY_FILE
        r.status = 0xC00000BAu; // STATUS_FILE_IS_A_DIRECTORY
        return r;
    }
    if (want_dir && !existed) {
        // Create the directory for create dispositions, else fail.
        if (disposition == 2 || disposition == 3 || disposition == 5 || disposition == 0) {
            if (!CreateDirectoryA(r.host.c_str(), nullptr)) {
                r.status = ce_win32_to_nt(GetLastError());
                return r;
            }
            existed = true;
            r.action = 2; // FILE_CREATED
        } else {
            r.status = 0xC0000034u;
            return r;
        }
    }
    DWORD access = 0;
    if (desired_access & 0x80000000u) access |= GENERIC_READ;
    if (desired_access & 0x40000000u) access |= GENERIC_WRITE;
    if (desired_access & 0x00000001u) access |= GENERIC_READ;   // FILE_READ_DATA
    if (desired_access & 0x00000002u) access |= GENERIC_WRITE;  // FILE_WRITE_DATA
    if (desired_access & 0x00000004u) access |= FILE_APPEND_DATA;
    if (desired_access & 0x00010000u) access |= DELETE;
    if (!access) access = GENERIC_READ;
    // The 360 CRT/Lua file paths may open a handle read-only and still issue
    // NtWriteFile (notably Lua's io.open(..., "a")). Open regular host files
    // read/write when possible and fall back to the requested access.
    DWORD open_access = access | GENERIC_READ | GENERIC_WRITE;
    DWORD disp = OPEN_EXISTING;
    uint32_t action = 1;
    switch (disposition) {
        case 0: disp = CREATE_ALWAYS; action = existed ? 0u : 2u; break; // supersede
        case 1: disp = OPEN_EXISTING; action = 1; break;                 // open
        case 2: disp = CREATE_NEW; action = 2; break;                    // create
        case 3: disp = OPEN_ALWAYS; action = existed ? 1u : 2u; break;   // open if
        case 4: disp = TRUNCATE_EXISTING; action = 3; break;             // overwrite
        case 5: disp = CREATE_ALWAYS; action = existed ? 3u : 2u; break; // overwrite if
        default: disp = OPEN_EXISTING; action = 1; break;
    }
    DWORD flags = FILE_ATTRIBUTE_NORMAL;
    if (want_dir || (existed && (fattrs & FILE_ATTRIBUTE_DIRECTORY))) flags |= FILE_FLAG_BACKUP_SEMANTICS;
    DWORD share = FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE;
    HANDLE h = CreateFileA(r.host.c_str(), open_access, share, nullptr, disp, flags, nullptr);
    if (h == INVALID_HANDLE_VALUE) {
        h = CreateFileA(r.host.c_str(), access, share, nullptr, disp, flags, nullptr);
    }
    if (h == INVALID_HANDLE_VALUE) {
        r.status = ce_win32_to_nt(GetLastError());
        return r;
    }
    auto f = std::make_shared<GFile>();
    f->h = h;
    f->host_path = r.host;
    f->writable = (access & (GENERIC_WRITE | FILE_APPEND_DATA)) != 0;
    uint32_t handle = g_next_file_handle.fetch_add(4);
    {
        std::lock_guard<std::mutex> lk(g_fs_mu);
        g_files[handle] = f;
    }
    r.status = 0;
    r.handle = handle;
    r.action = action;
    return r;
}

struct FsMeta {
    uint64_t creation = 0, access = 0, write = 0, change = 0;
    uint64_t size = 0, alloc = 0;
    uint32_t attrs = 0;
    uint64_t index = 0;
    bool is_dir = false;
};
static bool ce_file_meta(GFile& f, FsMeta& m) {
    if (f.is_stfs) {
        m.creation = 0; m.access = 0; m.write = 0; m.change = 0;
        m.size = f.stfs_entry.is_dir ? 0 : f.stfs_entry.size;
        m.alloc = (m.size + 0xFFFull) & ~0xFFFull;
        m.attrs = f.stfs_entry.is_dir ? FILE_ATTRIBUTE_DIRECTORY : FILE_ATTRIBUTE_NORMAL;
        m.is_dir = f.stfs_entry.is_dir;
        m.index = 0;
        return true;
    }
    BY_HANDLE_FILE_INFORMATION bi{};
    if (!GetFileInformationByHandle(f.h, &bi)) return false;
    m.creation = ((uint64_t)bi.ftCreationTime.dwHighDateTime << 32) | bi.ftCreationTime.dwLowDateTime;
    m.access = ((uint64_t)bi.ftLastAccessTime.dwHighDateTime << 32) | bi.ftLastAccessTime.dwLowDateTime;
    m.write = ((uint64_t)bi.ftLastWriteTime.dwHighDateTime << 32) | bi.ftLastWriteTime.dwLowDateTime;
    m.change = m.write;
    m.size = ((uint64_t)bi.nFileSizeHigh << 32) | bi.nFileSizeLow;
    m.alloc = (m.size + 0xFFFull) & ~0xFFFull;
    m.attrs = bi.dwFileAttributes;
    m.is_dir = (bi.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
    m.index = ((uint64_t)bi.nFileIndexHigh << 32) | bi.nFileIndexLow;
    return true;
}
static void ce_fill_network_open_info(GFile& f, FsMeta& m, uint8_t* base, uint32_t dst) {
    gw64(base, dst + 0x00, m.creation);
    gw64(base, dst + 0x08, m.access);
    gw64(base, dst + 0x10, m.write);
    gw64(base, dst + 0x18, m.change);
    gw64(base, dst + 0x20, m.alloc);
    gw64(base, dst + 0x28, m.size);
    gw32(base, dst + 0x30, m.attrs);
    gw32(base, dst + 0x34, 0);
}
static void ce_signal_event_handle(uint8_t* base, uint32_t h) {
    if (!h) return;
    auto o = ce_obj_by_handle(h);
    if (o && o->kind == GKind::Event) {
        {
            std::lock_guard<std::mutex> lk(o->m);
            o->signaled = true;
            ce_store_state_locked(*o, base);
        }
        o->cv.notify_all();
    }
}

PPCContext* hle_current_context() { return tls_cur ? tls_cur->ctx : nullptr; }

// ---------------------------------------------------------------------------
// XEX import pointer slots (data imports).
// The image stores unresolved import records ((lib << 16) | ordinal, stored
// little-endian) in the .rdata slots. The real loader replaces each slot with
// the address of the exported kernel variable, and guest code loads that slot
// with a big-endian lwz and dereferences it. Leave them unresolved and the
// guest reads a bogus pointer (e.g. 0x59000100 for KeDebugMonitorData).
// ---------------------------------------------------------------------------
static uint32_t g_ke_timestamp_addr = 0;

void hle_patch_imports(uint8_t* base) {
    constexpr uint32_t kKDataBase = 0x90000000u;
    if (!VirtualAlloc(base + kKDataBase, 0x10000, MEM_COMMIT, PAGE_READWRITE))
        std::fprintf(stderr, "[IMPORT] kdata commit failed err=%lu\n", GetLastError());
    std::memset(base + kKDataBase, 0, 0x10000);
    uint32_t kcur = kKDataBase;
    auto kalloc = [&](uint32_t n) -> uint32_t {
        n = (n + 15u) & ~15u;
        uint32_t a = kcur; kcur += n; return a;
    };
    auto w8 = [&](uint32_t a, uint8_t v) { base[a] = v; };
    auto w16 = [&](uint32_t a, uint16_t v) {
        uint16_t b = _byteswap_ushort(v); std::memcpy(base + a, &b, 2);
    };
    auto w32 = [&](uint32_t a, uint32_t v) { gw32(base, a, v); };
    auto slot = [&](uint32_t addr, uint32_t val) { gw32(base, addr, val); };

    // KeDebugMonitorData / KeCertMonitorData: pointer to a 4-byte zero word
    // (debugger/cert monitors disabled, same as Xenia/rexglue).
    uint32_t dbg = kalloc(4);   slot(0x820008FCu, dbg);
    uint32_t cert = kalloc(4);  slot(0x82000950u, cert);

    // XboxHardwareInfo (16 bytes): flags=0x20, cpu_count=6.
    uint32_t hw = kalloc(16);
    w32(hw + 0, 0x20u);
    w8(hw + 4, 6);
    slot(0x82000860u, hw);

    // XboxKrnlVersion (8 bytes): 2.0.FFFF.8000.
    uint32_t kv = kalloc(8);
    w16(kv + 0, 2);
    w16(kv + 2, 0xFFFF);
    w16(kv + 4, 0xFFFF);
    w16(kv + 6, 0x8000);
    slot(0x820008B0u, kv);

    // KeTimeStampBundle: interrupt_time u64, system_time u64, tick_count u32
    // at +0x10, reserved u32. tick_count is refreshed by gpu_time_thread.
    uint32_t ts = kalloc(0x18);
    w32(ts + 0x10, (uint32_t)GetTickCount64());
    g_ke_timestamp_addr = ts;
    slot(0x8200086Cu, ts);

    // XexExecutableModuleHandle: slot -> p1 -> module struct p2;
    // p2+0x58 -> fake XEX header p3 (RtlImageXexHeaderField is HLE).
    uint32_t p1 = kalloc(4), p2 = kalloc(0x100), p3 = kalloc(0x100);
    gw32(base, p1, p2);
    gw32(base, p2 + 0x58, p3);
    slot(0x82000890u, p1);

    // ExEventObjectType / ExThreadObjectType: pointer to zeroed object type.
    uint32_t evt = kalloc(0x40), thr = kalloc(0x40);
    slot(0x820008C4u, evt);
    slot(0x8200090Cu, thr);

    // Vd globals.
    uint32_t vddev = kalloc(4); slot(0x82000954u, vddev);
    uint32_t vdxam = kalloc(4); slot(0x82000958u, vdxam);
    uint32_t vdclk = kalloc(4); w32(vdclk, 500); slot(0x820009C4u, vdclk);
    uint32_t vdlock = kalloc(0x28); slot(0x820009D4u, vdlock);

    // ExLoadedCommandLine: char* string (same layout as Xenia).
    uint32_t cmd = kalloc(64);
    const char* cl = "\"default.xex\"";
    std::memcpy(base + cmd, cl, std::strlen(cl) + 1);
    slot(0x82000A0Cu, cmd);

    std::fprintf(stderr, "[IMPORT] patched data slots: hw=%08x ts=%08x dbg=%08x cert=%08x vd=%08x/%08x clk=%08x lock=%08x cmd=%08x\n",
        hw, ts, dbg, cert, vddev, vdxam, vdclk, vdlock, cmd);
    std::fflush(stderr);
}

void hle_attach_main_thread(PPCContext& ctx, uint8_t* base) {
    g_hle_base = base;
    auto* st = new ThreadLocalState();
    st->base = base;
    st->is_main = true;
    st->ctx = &ctx;
    uint32_t pcr = (uint32_t)ctx.r13.u32;
    uint32_t kth = pcr + 0x400;
    uint32_t tls_block = pcr + 0x1000;
    uint32_t tid = g_ce_next_tid.fetch_add(1);
    st->tid = tid;
    st->pcr = pcr;
    st->guest_obj = kth;
    gw32(base, pcr + 0x00, tls_block);
    gw32(base, pcr + 0x30, pcr);
    gw32(base, pcr + 0x70, (uint32_t)((uint64_t)ctx.r1.u64 - 0x100000u));
    gw32(base, pcr + 0x100, kth);
    gw32(base, pcr + 0x150, 0);
    gw32(base, kth + 0x14C, tid);
    gw32(base, kth + 0x150, 0);
    gw32(base, kth + 0x160, 0);
    gw32(base, kth + 0x17C, 1);
    auto th = std::make_shared<GObj>();
    th->kind = GKind::Thread;
    th->tid = tid;
    th->guest_obj = kth;
    th->cpu = 0;
    th->pcr = pcr;
    base[pcr + 0x10C] = 0;
    base[kth + 0xBF] = 0;
    {
        std::lock_guard<std::mutex> lk(g_obj_mu);
        th->handle = ce_new_handle_locked();
        ce_register_handle_locked(th.get());
        g_ce_threads.push_back(th);
    }
    st->handle = th->handle;
    st->self = th.get();
    th->ctx = &ctx;
    th->host_tid = GetCurrentThreadId();
    th->hle_stats = &tls_hle_stats;
    tls_cur = st;
}

void __imp__10(PPCContext& __restrict ctx, uint8_t* base) { (void)base; hle_note(__FUNCTION__); ctx.r3.u64 = 0; }
void __imp__12(PPCContext& __restrict ctx, uint8_t* base) { (void)base; hle_note(__FUNCTION__); ctx.r3.u64 = 0; }
void __imp__183(PPCContext& __restrict ctx, uint8_t* base) { (void)base; hle_note(__FUNCTION__); ctx.r3.u64 = 0; }
void __imp__277(PPCContext& __restrict ctx, uint8_t* base) { (void)base; hle_note(__FUNCTION__); ctx.r3.u64 = 0; }
void __imp__4(PPCContext& __restrict ctx, uint8_t* base) { (void)base; hle_note(__FUNCTION__); ctx.r3.u64 = 0; }
void __imp__61(PPCContext& __restrict ctx, uint8_t* base) { (void)base; hle_note(__FUNCTION__); ctx.r3.u64 = 0; }
void __imp__7(PPCContext& __restrict ctx, uint8_t* base) { (void)base; hle_note(__FUNCTION__); ctx.r3.u64 = 0; }
void __imp__Category(PPCContext& __restrict ctx, uint8_t* base) { (void)base; hle_note(__FUNCTION__); ctx.r3.u64 = 0; }
void __imp__Count(PPCContext& __restrict ctx, uint8_t* base) { (void)base; hle_note(__FUNCTION__); ctx.r3.u64 = 0; }
void __imp__DbgPrint(PPCContext& __restrict ctx, uint8_t* base) {
    hle_note(__FUNCTION__);
    uint32_t sp = ctx.r3.u32;
    if (sp >= 0x10000u && sp < 0xFFFF0000u) {
        char buf[400];
        int n = 0;
        for (; n < 380; n++) {
            char c = (char)base[sp + (uint32_t)n];
            if (!c) break;
            buf[n] = c;
        }
        buf[n] = 0;
        static std::atomic<int> dbg_n{0};
        int dn = dbg_n.fetch_add(1);
        if (dn < 4000) {
            std::fprintf(stderr, "[DBGPRINT %d] t=%u %s\n", dn, ce_cur_tid(), buf);
            std::fflush(stderr);
        }
    }
    ctx.r3.u64 = 0;
}
// ExAllocatePool(POOL_TYPE PoolType, SIZE_T NumberOfBytes) -> PVOID
void __imp__ExAllocatePool(PPCContext& __restrict ctx, uint8_t* base) {
    (void)base; hle_note(__FUNCTION__);
    ctx.r3.u64 = heap_alloc(ctx.r4.u32);
}
void __imp__ExCreateThread(PPCContext& __restrict ctx, uint8_t* base) {
    hle_note(__FUNCTION__);
    uint32_t handle_ptr = ctx.r3.u32;
    uint32_t stack_size = ctx.r4.u32;
    uint32_t tid_ptr = ctx.r5.u32;
    uint32_t startup = ctx.r6.u32;
    uint32_t start_addr = ctx.r7.u32;
    uint32_t start_ctx = ctx.r8.u32;
    uint32_t flags = ctx.r9.u32;
    std::fprintf(stderr, "[ExCreateThread] lr=%08x handle*=%08x stack=%x tid*=%08x startup=%08x start=%08x ctx=%08x flags=%08x\n",
        ctx.lr, handle_ptr, stack_size, tid_ptr, startup, start_addr, start_ctx, flags);
    std::fflush(stderr);
    if (stack_size == 0) stack_size = 0x40000u;
    stack_size = (stack_size + 0xFFFu) & ~0xFFFu;
    if (stack_size < 0x4000u) stack_size = 0x4000u;
    uint32_t stack_base = heap_alloc(stack_size);
    uint32_t pcr = heap_alloc(0x400);
    uint32_t kth = heap_alloc(0x400);
    uint32_t tls_block = heap_alloc(0x1000);
    uint32_t tid = g_ce_next_tid.fetch_add(1);
    std::fprintf(stderr, "[ExCreateThread] -> tid=%u kth=%08x pcr=%08x stk=%08x sz=%x\n", tid, kth, pcr, stack_base, stack_size); std::fflush(stderr);
    gw32(base, pcr + 0x00, tls_block);
    gw32(base, pcr + 0x30, pcr);
    gw32(base, pcr + 0x70, stack_base + stack_size);
    gw32(base, pcr + 0x100, kth);
    gw32(base, pcr + 0x150, 0);
    gw32(base, kth + 0x14C, tid);
    gw32(base, kth + 0x150, start_addr);
    gw32(base, kth + 0x160, 0);
    gw32(base, kth + 0x16C, flags);
    gw32(base, kth + 0x17C, 1);
    auto th = std::make_shared<GObj>();
    th->kind = GKind::Thread;
    th->tid = tid;
    th->guest_obj = kth;
    th->suspend_count = (flags & 1u) ? 1 : 0;
    {
        uint32_t parent_cpu = (tls_cur && tls_cur->self) ? tls_cur->self->cpu : 0;
        uint8_t pm = (uint8_t)((flags >> 24) & 0xFF);
        uint32_t cpu = parent_cpu;
        if (pm) {
            uint32_t bit = 0;
            while ((pm >> (bit + 1)) != 0 && bit < 7) bit++;
            cpu = bit;
        }
        if (cpu >= 6) cpu = 5;
        th->cpu = (uint8_t)cpu;
        th->pcr = pcr;
        base[pcr + 0x10C] = (uint8_t)cpu;
        base[kth + 0xBF] = (uint8_t)cpu;
    }
    {
        std::lock_guard<std::mutex> lk(g_obj_mu);
        th->handle = ce_new_handle_locked();
        ce_register_handle_locked(th.get());
        g_ce_threads.push_back(th);
    }
    if (handle_ptr) gw32(base, handle_ptr, (flags & 0x80u) ? kth : th->handle);
    if (tid_ptr) gw32(base, tid_ptr, tid);
    auto* a = new ThreadStartArgs{ base, th, startup, start_addr, start_ctx, pcr, kth, stack_base, stack_size, tid };
    std::fprintf(stderr, "[ExCreateThread]    handle=%08x th=%p susp=%d cpu=%d\n", th->handle, (void*)th.get(), th->suspend_count, (int)th->cpu); std::fflush(stderr);
    std::thread(ce_guest_thread_main, a).detach();
    ctx.r3.u64 = 0;
}
// ExFreePool(PVOID P)
void __imp__ExFreePool(PPCContext& __restrict ctx, uint8_t* base) {
    (void)base; hle_note(__FUNCTION__);
    heap_free(ctx.r3.u32);
    ctx.r3.u64 = 0;
}
void __imp__ExGetXConfigSetting(PPCContext& __restrict ctx, uint8_t* base) { (void)base; hle_note(__FUNCTION__); ctx.r3.u64 = 0; }
void __imp__ExRegisterTitleTerminateNotification(PPCContext& __restrict ctx, uint8_t* base) { (void)base; hle_note(__FUNCTION__); ctx.r3.u64 = 0; }
void __imp__ExTerminateThread(PPCContext& __restrict ctx, uint8_t* base) {
    (void)base; hle_note(__FUNCTION__);
    GObj* self = tls_cur ? tls_cur->self : nullptr;
    if (self) {
        {
            std::lock_guard<std::mutex> lk(self->m);
            self->exited = true;
            self->signaled = true;
            self->exit_code = ctx.r3.u32;
        }
        self->cv.notify_all();
    }
    if (tls_cur && !tls_cur->is_main) {
        ExitThread((DWORD)ctx.r3.u32);
    }
    ctx.r3.u64 = 0;
}
void __imp__G(PPCContext& __restrict ctx, uint8_t* base) { (void)base; hle_note(__FUNCTION__); ctx.r3.u64 = 0; }
void __imp__HalReturnToFirmware(PPCContext& __restrict ctx, uint8_t* base) { (void)base; hle_note(__FUNCTION__); ctx.r3.u64 = 0; }
void __imp__Import(PPCContext& __restrict ctx, uint8_t* base) { (void)base; hle_note(__FUNCTION__); ctx.r3.u64 = 0; }
static std::mutex g_slist_mu;
void __imp__InterlockedPopEntrySList(PPCContext& __restrict ctx, uint8_t* base) {
    hle_note(__FUNCTION__);
    uint32_t hdr = ctx.r3.u32;
    uint32_t popped = 0;
    if (hdr && hdr < 0xFFF00000u) {
        std::lock_guard<std::mutex> lk(g_slist_mu);
        uint32_t head = gr32(base, hdr);
        if (head >= 0x10000u && head < 0xFFF00000u) {
            uint32_t next = gr32(base, head);
            uint16_t depth = (uint16_t)((base[hdr + 4] << 8) | base[hdr + 5]);
            gw32(base, hdr, next);
            depth = (uint16_t)(depth - 1);
            base[hdr + 4] = (uint8_t)(depth >> 8);
            base[hdr + 5] = (uint8_t)(depth & 0xFF);
            popped = head;
        }
    }
    ctx.r3.u64 = popped;
}
void __imp__Inventory(PPCContext& __restrict ctx, uint8_t* base) { (void)base; hle_note(__FUNCTION__); ctx.r3.u64 = 0; }
// Real mutual exclusion for kernel spinlocks (KfAcquireSpinLock etc.). The
// D3D9 ring submission paths are guarded by these locks and run concurrently
// with our synthetic vblank/GPU-callback host threads.
static std::mutex g_hle_spin_mu;
static std::unordered_map<uint32_t, std::mutex*> g_hle_spin_locks;
static std::mutex* hle_spin_for(uint32_t addr) {
    uint32_t key = addr & ~3u;
    std::lock_guard<std::mutex> lk(g_hle_spin_mu);
    auto it = g_hle_spin_locks.find(key);
    if (it != g_hle_spin_locks.end()) return it->second;
    auto* m = new std::mutex();
    g_hle_spin_locks.emplace(key, m);
    return m;
}
void __imp__KeAcquireSpinLockAtRaisedIrql(PPCContext& __restrict ctx, uint8_t* base) {
    (void)base; hle_note(__FUNCTION__);
    uint32_t addr = ctx.r3.u32;
    if (addr) hle_spin_for(addr)->lock();
    ctx.r3.u64 = 0;
}
void __imp__KeBugCheck(PPCContext& __restrict ctx, uint8_t* base) { (void)base; hle_note(__FUNCTION__); ctx.r3.u64 = 0; }
void __imp__KeBugCheckEx(PPCContext& __restrict ctx, uint8_t* base) { (void)base; hle_note(__FUNCTION__); ctx.r3.u64 = 0; }
void __imp__KeDelayExecutionThread(PPCContext& __restrict ctx, uint8_t* base) {
    hle_note(__FUNCTION__);
    tls_hle_stats.kdelay_calls++;
    uint32_t ptr = ctx.r5.u32;
    int64_t val = 0;
    if (ptr) val = (int64_t)gr64(base, ptr);
    { static std::atomic<int> n{0}; if (n.fetch_add(1) < 12) { std::fprintf(stderr, "[DBG Delay] tid=%u lr=%08x r3=%u r4=%u interval=%lld\n", ce_cur_tid(), (unsigned)ctx.lr, ctx.r3.u32, ctx.r4.u32, (long long)val); std::fflush(stderr); } }
    uint32_t ms = 0;
    if (ptr) {
        if (val < 0) {
            uint64_t ticks = (uint64_t)(-(val + 1)) + 1;
            uint64_t m = (ticks + 9999) / 10000;
            ms = m > 100000ull ? 100000u : (uint32_t)m;
        } else if (val > 0) {
            uint64_t now = ce_guest_time();
            if ((uint64_t)val > now) {
                uint64_t m = ((uint64_t)val - now + 9999) / 10000;
                ms = m > 100000ull ? 100000u : (uint32_t)m;
            }
        }
    }
    if (ms) {
        auto t0 = std::chrono::steady_clock::now();
        hle_sleep_us((uint64_t)ms * 1000ull);
        tls_hle_stats.kdelay_ns += (unsigned long long)std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - t0).count();
    } else {
        tls_hle_stats.kdelay0_calls++;
        std::this_thread::yield();
    }
    ctx.r3.u64 = 0;
}
void __imp__KeEnterCriticalRegion(PPCContext& __restrict ctx, uint8_t* base) { (void)base; hle_note(__FUNCTION__); ctx.r3.u64 = 0; }
static std::atomic<uint32_t> g_process_type{1};
void __imp__KeGetCurrentProcessType(PPCContext& __restrict ctx, uint8_t* base) { (void)base; hle_note(__FUNCTION__); ctx.r3.u64 = g_process_type.load(std::memory_order_relaxed); }
void __imp__KeSetCurrentProcessType(PPCContext& __restrict ctx, uint8_t* base) {
    (void)base; hle_note(__FUNCTION__);
    { static std::atomic<int> n{0}; if (n.fetch_add(1) < 12) { std::fprintf(stderr, "[PROCTYPE] set %u tid=%u lr=%08x\n", ctx.r3.u32, ce_cur_tid(), (unsigned)ctx.lr); std::fflush(stderr); } }
    g_process_type.store(ctx.r3.u32, std::memory_order_relaxed);
    ctx.r3.u64 = 0;
}
void __imp__KeInitializeDpc(PPCContext& __restrict ctx, uint8_t* base) {
    hle_note(__FUNCTION__);
    // XDPC: +0 type/importance/number, +4 flink, +8 blink, +12 routine,
    //       +16 context, +20 arg1, +24 arg2.
    uint32_t dpc = ctx.r3.u32;
    if (dpc) {
        gw32(base, dpc + 0, 0x13000000u); // type = DpcObject (19)
        gw32(base, dpc + 4, 0u);
        gw32(base, dpc + 8, 0u);
        gw32(base, dpc + 12, ctx.r4.u32);
        gw32(base, dpc + 16, ctx.r5.u32);
        gw32(base, dpc + 20, 0u);
        gw32(base, dpc + 24, 0u);
    }
    ctx.r3.u64 = 0;
}
void __imp__KeInsertQueueDpc(PPCContext& __restrict ctx, uint8_t* base) {
    hle_note(__FUNCTION__);
    uint32_t dpc = ctx.r3.u32;
    uint32_t arg1 = ctx.r4.u32;
    uint32_t arg2 = ctx.r5.u32;
    uint32_t routine = dpc ? gr32(base, dpc + 12) : 0;
    uint32_t context = dpc ? gr32(base, dpc + 16) : 0;
    if (!dpc || !routine) { ctx.r3.u64 = 0; return; }
    gw32(base, dpc + 20, arg1);
    gw32(base, dpc + 24, arg2);
    {
        static std::atomic<int> n{0};
        if (n.fetch_add(1) < 16) {
            std::fprintf(stderr, "[DPC] queue dpc=%08x routine=%08x ctx=%08x a1=%08x a2=%08x tid=%u\n",
                dpc, routine, context, arg1, arg2, ce_cur_tid());
            std::fflush(stderr);
        }
    }
    ctx.r3.u64 = 1;
    hle_dpc_queue(base, dpc, routine, context, arg1, arg2);
}
void __imp__KeLeaveCriticalRegion(PPCContext& __restrict ctx, uint8_t* base) { (void)base; hle_note(__FUNCTION__); ctx.r3.u64 = 0; }
void __imp__KeLockL2(PPCContext& __restrict ctx, uint8_t* base) { (void)base; hle_note(__FUNCTION__); ctx.r3.u64 = 0; }
void __imp__KeQueryBasePriorityThread(PPCContext& __restrict ctx, uint8_t* base) { (void)base; hle_note(__FUNCTION__); ctx.r3.u64 = 0; }
void __imp__KeQueryPerformanceFrequency(PPCContext& __restrict ctx, uint8_t* base) { (void)base; hle_note(__FUNCTION__); ctx.r3.u64 = 49875000ull; }
void __imp__KeQuerySystemTime(PPCContext& __restrict ctx, uint8_t* base) {
    (void)base; hle_note(__FUNCTION__);
    if (ctx.r3.u32) gw64(base, ctx.r3.u32, ce_guest_time());
    ctx.r3.u64 = 0;
}
void __imp__KeReleaseSpinLockFromRaisedIrql(PPCContext& __restrict ctx, uint8_t* base) {
    (void)base; hle_note(__FUNCTION__);
    uint32_t addr = ctx.r3.u32;
    if (addr) hle_spin_for(addr)->unlock();
    ctx.r3.u64 = 0;
}
void __imp__KeResetEvent(PPCContext& __restrict ctx, uint8_t* base) {
    hle_note(__FUNCTION__);
    auto o = ce_native_obj(base, ctx.r3.u32, true);
    uint32_t prev = 0;
    if (o) {
        std::lock_guard<std::mutex> lk(o->m);
        ce_refresh_locked(*o, base);
        prev = o->signaled ? 1 : 0;
        o->signaled = false;
        ce_store_state_locked(*o, base);
    }
    ctx.r3.u64 = prev;
}
void __imp__KeSetAffinityThread(PPCContext& __restrict ctx, uint8_t* base) {
    hle_note(__FUNCTION__);
    uint32_t thread_ptr = ctx.r3.u32;
    uint32_t affinity = ctx.r4.u32;
    uint32_t prev_ptr = ctx.r5.u32;
    if (!affinity) { ctx.r3.u64 = 0xC000000Dull; return; }
    auto o = ce_obj_by_native(thread_ptr);
    if (!o || o->kind != GKind::Thread) { ctx.r3.u64 = 0xC0000008ull; return; }
    uint8_t old_cpu = o->cpu;
    uint8_t new_cpu = 0;
    uint32_t m = affinity & 0xFFu;
    while (m > 1) { m >>= 1; new_cpu++; }
    if (new_cpu >= 6) new_cpu = 5;
    o->cpu = new_cpu;
    if (o->pcr) base[o->pcr + 0x10C] = new_cpu;
    if (o->guest_obj) base[o->guest_obj + 0xBF] = new_cpu;
    if (prev_ptr) gw32(base, prev_ptr, 1u << old_cpu);
    {
        static std::atomic<int> n{0};
        if (n.fetch_add(1) < 40) {
            std::fprintf(stderr, "[AFF] tid=%u thread=%08x affinity=%08x cpu=%u->%u lr=%08x\n",
                ce_cur_tid(), thread_ptr, affinity, old_cpu, new_cpu, ctx.lr);
            std::fflush(stderr);
        }
    }
    ctx.r3.u64 = 0;
}
void __imp__KeSetBasePriorityThread(PPCContext& __restrict ctx, uint8_t* base) { (void)base; hle_note(__FUNCTION__); ctx.r3.u64 = 0; }
void __imp__KeSetEvent(PPCContext& __restrict ctx, uint8_t* base) {
    hle_note(__FUNCTION__);
    { static std::atomic<int> n{0}; if (n.fetch_add(1) < 40) {
        std::fprintf(stderr, "[KSET] tid=%u lr=%08x r3=%08x r4=%u r5=%u\n",
            ce_cur_tid(), (unsigned)ctx.lr, ctx.r3.u32, ctx.r4.u32, ctx.r5.u32);
        std::fflush(stderr);
    } }
    auto o = ce_native_obj(base, ctx.r3.u32, true);
    uint32_t prev = 0;
    if (o && o->kind == GKind::Event) {
        {
            std::lock_guard<std::mutex> lk(o->m);
            ce_refresh_locked(*o, base);
            prev = o->signaled ? 1 : 0;
            o->signaled = true;
            ce_store_state_locked(*o, base);
        }
        o->cv.notify_all();
    } else if (o) {
        {
            std::lock_guard<std::mutex> lk(o->m);
            ce_refresh_locked(*o, base);
            prev = ce_state_word_locked(*o);
            if (o->kind == GKind::Mutant) { o->count = 1; o->owner_tid = 0; }
            else if (o->kind == GKind::Semaphore) { if (o->count < o->limit) o->count++; dc_setev_sem.fetch_add(1, std::memory_order_relaxed); }
            else if (o->kind == GKind::Thread) { o->exited = true; o->signaled = true; }
            ce_store_state_locked(*o, base);
        }
        o->cv.notify_all();
    }
    ctx.r3.u64 = prev;
}
void __imp__KeTlsAlloc(PPCContext& __restrict ctx, uint8_t* base) {
    (void)base; hle_note(__FUNCTION__);
    for (;;) {
        uint64_t used = g_tls_used.load();
        if (used == ~0ull) { ctx.r3.u64 = 0xFFFFFFFFu; return; }
        int i = 0;
        while (used & (1ull << i)) i++;
        if (g_tls_used.compare_exchange_weak(used, used | (1ull << i))) {
            if (tls_cur && i < 256) tls_cur->tls[i] = 0;
            ctx.r3.u64 = (uint32_t)i;
            return;
        }
    }
}
void __imp__KeTlsFree(PPCContext& __restrict ctx, uint8_t* base) {
    (void)base; hle_note(__FUNCTION__);
    uint32_t idx = ctx.r3.u32;
    if (idx < 64) g_tls_used.fetch_and(~(1ull << idx));
    ctx.r3.u64 = 1;
}
void __imp__KeTlsGetValue(PPCContext& __restrict ctx, uint8_t* base) {
    (void)base; hle_note(__FUNCTION__);
    uint32_t idx = ctx.r3.u32;
    ctx.r3.u64 = (tls_cur && idx < 256) ? tls_cur->tls[idx] : 0;
}
void __imp__KeTlsSetValue(PPCContext& __restrict ctx, uint8_t* base) {
    (void)base; hle_note(__FUNCTION__);
    uint32_t idx = ctx.r3.u32;
    if (tls_cur && idx < 256) tls_cur->tls[idx] = ctx.r4.u32;
    ctx.r3.u64 = 1;
}
void __imp__KeUnlockL2(PPCContext& __restrict ctx, uint8_t* base) { (void)base; hle_note(__FUNCTION__); ctx.r3.u64 = 0; }
void __imp__KeWaitForMultipleObjects(PPCContext& __restrict ctx, uint8_t* base) {
    hle_note(__FUNCTION__);
    uint32_t count = ctx.r3.u32;
    uint32_t objs_ptr = ctx.r4.u32;
    uint32_t wait_type = ctx.r5.u32;
    uint32_t timeout_ptr = ctx.r9.u32;
    { static std::atomic<int> n{0}; if (n.fetch_add(1) < 30) {
        std::fprintf(stderr, "[KWM] tid=%u lr=%08x count=%u any=%u objs=", ce_cur_tid(), (unsigned)ctx.lr, count, wait_type);
        for (uint32_t i = 0; i < count && i < 8; i++) std::fprintf(stderr, " %08x", gr32(base, objs_ptr + i * 4));
        std::fprintf(stderr, "\n"); std::fflush(stderr);
    } }
    if (count == 0 || count > 64) { ctx.r3.u64 = 0xC000000Dull; return; }
    std::vector<GObj*> objs;
    for (uint32_t i = 0; i < count; i++) {
        uint32_t op = gr32(base, objs_ptr + i * 4);
        auto o = ce_native_obj(base, op, true);
        if (!o) { ctx.r3.u64 = 0xC000000Dull; return; }
        objs.push_back(o);
    }
    ctx.r3.u64 = ce_wait_multi(objs, wait_type != 0, ce_timeout_ms(base, timeout_ptr), base);
}
void __imp__KeWaitForSingleObject(PPCContext& __restrict ctx, uint8_t* base) {
    hle_note(__FUNCTION__);
    auto o = ce_native_obj(base, ctx.r3.u32, true);
    if (!o) { ctx.r3.u64 = 0; return; }
    ctx.r3.u64 = ce_wait_one(o, ce_timeout_ms(base, ctx.r7.u32), base);
}
void __imp__KfAcquireSpinLock(PPCContext& __restrict ctx, uint8_t* base) {
    (void)base; hle_note(__FUNCTION__);
    uint32_t addr = ctx.r3.u32;
    if (addr) hle_spin_for(addr)->lock();
    ctx.r3.u64 = 0;
}
void __imp__KfReleaseSpinLock(PPCContext& __restrict ctx, uint8_t* base) {
    (void)base; hle_note(__FUNCTION__);
    uint32_t addr = ctx.r3.u32;
    if (addr) hle_spin_for(addr)->unlock();
    ctx.r3.u64 = 0;
}
void __imp__KiApcNormalRoutineNop(PPCContext& __restrict ctx, uint8_t* base) { (void)base; hle_note(__FUNCTION__); ctx.r3.u64 = 0; }
void __imp__MGS5(PPCContext& __restrict ctx, uint8_t* base) { (void)base; hle_note(__FUNCTION__); ctx.r3.u64 = 0; }
// signature not yet confirmed -- log the arguments for the next triage run
void __imp__MmAllocatePhysicalMemoryEx(PPCContext& __restrict ctx, uint8_t* base) {
    (void)base; hle_note(__FUNCTION__);
    uint32_t flags = ctx.r3.u32;
    uint32_t size = ctx.r4.u32;
    uint32_t protect = ctx.r5.u32;
    uint32_t min_addr = ctx.r6.u32;
    uint32_t max_addr = ctx.r7.u32;
    uint32_t alignment = ctx.r8.u32;
    (void)max_addr;
    uint32_t align = alignment ? alignment : 0x1000u;
    if (protect & 0x00010000u) align = align < 0x10000u ? 0x10000u : align; // large pages hint
    uint32_t ptr = heap_alloc_aligned(size, align);
    if (min_addr && ptr && ptr < min_addr) {
        // Best effort: ours is a linear first-fit heap, nothing special to do.
    }
    { static std::atomic<int> n{0}; if (n.fetch_add(1) < 40) {
        std::fprintf(stderr, "[MEM] MmAllocatePhysicalMemoryEx flags=%x size=%x prot=%x align=%x -> %08x\n",
            flags, size, protect, alignment, ptr);
        std::fflush(stderr);
    } }
    ctx.r3.u64 = ptr;
}
void __imp__MmFreePhysicalMemory(PPCContext& __restrict ctx, uint8_t* base) {
    (void)base; hle_note(__FUNCTION__);
    heap_free(ctx.r4.u32);
    ctx.r3.u64 = 0;
}
void __imp__MmGetPhysicalAddress(PPCContext& __restrict ctx, uint8_t* base) {
    (void)base; hle_note(__FUNCTION__);
    uint32_t va = ctx.r3.u32;
    ctx.r3.u64 = (va & 0x1FFFFFFFu) + ((((va >> 20) + 0x200u) & 0x1000u));
}
void __imp__MmLockAndMapSegmentArray(PPCContext& __restrict ctx, uint8_t* base) { (void)base; hle_note(__FUNCTION__); ctx.r3.u64 = 0; }
void __imp__MmMapIoSpace(PPCContext& __restrict ctx, uint8_t* base) {
    (void)base; hle_note(__FUNCTION__);
    ctx.r3.u64 = ctx.r4.u32; // return the source address (used for XMA contexts)
}
void __imp__MmQueryAddressProtect(PPCContext& __restrict ctx, uint8_t* base) {
    (void)base; hle_note(__FUNCTION__);
    ctx.r3.u64 = 0x4; // X_PAGE_READWRITE
}
void __imp__MmUnlockAndUnmapSegmentArray(PPCContext& __restrict ctx, uint8_t* base) { (void)base; hle_note(__FUNCTION__); ctx.r3.u64 = 0; }
void __imp__NetDll_WSACleanup(PPCContext& __restrict ctx, uint8_t* base) { (void)base; hle_note(__FUNCTION__); ctx.r3.u64 = 0; }
void __imp__NetDll_WSACloseEvent(PPCContext& __restrict ctx, uint8_t* base) {
    (void)base; hle_note(__FUNCTION__);
    ce_unregister_handle(ctx.r3.u32);
    ctx.r3.u64 = 1;
}
void __imp__NetDll_WSACreateEvent(PPCContext& __restrict ctx, uint8_t* base) {
    hle_note(__FUNCTION__);
    auto o = ce_make_obj(GKind::Event, 0, 0);
    o->manual_reset = true;
    o->signaled = false;
    ce_init_dispatch_header(*o, base, 0);
    ctx.r3.u64 = o->handle;
}
void __imp__NetDll_WSAEventSelect(PPCContext& __restrict ctx, uint8_t* base) { (void)base; hle_note(__FUNCTION__); ctx.r3.u64 = 0; }
void __imp__NetDll_WSAGetLastError(PPCContext& __restrict ctx, uint8_t* base) { (void)base; hle_note(__FUNCTION__); ctx.r3.u64 = 0; }
void __imp__NetDll_WSAResetEvent(PPCContext& __restrict ctx, uint8_t* base) {
    (void)base; hle_note(__FUNCTION__);
    auto o = ce_obj_by_handle(ctx.r3.u32);
    if (o && o->kind == GKind::Event) {
        std::lock_guard<std::mutex> lk(o->m);
        o->signaled = false;
    }
    ctx.r3.u64 = 1;
}
void __imp__NetDll_WSASetEvent(PPCContext& __restrict ctx, uint8_t* base) {
    (void)base; hle_note(__FUNCTION__);
    auto o = ce_obj_by_handle(ctx.r3.u32);
    if (o && o->kind == GKind::Event) {
        {
            std::lock_guard<std::mutex> lk(o->m);
            o->signaled = true;
        }
        o->cv.notify_all();
    }
    ctx.r3.u64 = 1;
}
void __imp__NetDll_WSAStartup(PPCContext& __restrict ctx, uint8_t* base) { (void)base; hle_note(__FUNCTION__); ctx.r3.u64 = 0; }
void __imp__NetDll_WSAWaitForMultipleEvents(PPCContext& __restrict ctx, uint8_t* base) {
    hle_note(__FUNCTION__);
    uint32_t count = ctx.r3.u32;
    uint32_t handles_ptr = ctx.r4.u32;
    uint32_t wait_all = ctx.r5.u32;
    uint32_t timeout_ms = ctx.r6.u32;
    if (count == 0 || count > 64) { ctx.r3.u64 = 10022ull; return; } // WSAEINVAL
    std::vector<GObj*> objs;
    for (uint32_t i = 0; i < count; i++) {
        uint32_t h = gr32(base, handles_ptr + i * 4);
        auto o = ce_obj_by_handle(h);
        if (!o) { ctx.r3.u64 = 10009ull; return; } // WSAEBADF
        objs.push_back(o);
    }
    uint32_t tmo = (timeout_ms == 0xFFFFFFFFu) ? 0xFFFFFFFFu : timeout_ms;
    uint32_t r = ce_wait_multi(objs, wait_all == 0, tmo, base);
    if (r == 0x102) ctx.r3.u64 = 258; // WSA_WAIT_TIMEOUT
    else ctx.r3.u64 = r;               // WSA_WAIT_EVENT_0 + index
}
void __imp__NetDll_XHttpCloseHandle(PPCContext& __restrict ctx, uint8_t* base) { (void)base; hle_note(__FUNCTION__); ctx.r3.u64 = 0; }
void __imp__NetDll_XHttpConnect(PPCContext& __restrict ctx, uint8_t* base) { (void)base; hle_note(__FUNCTION__); ctx.r3.u64 = 0; }
void __imp__NetDll_XHttpCrackUrl(PPCContext& __restrict ctx, uint8_t* base) { (void)base; hle_note(__FUNCTION__); ctx.r3.u64 = 0; }
void __imp__NetDll_XHttpDoWork(PPCContext& __restrict ctx, uint8_t* base) { (void)base; hle_note(__FUNCTION__); ctx.r3.u64 = 0; }
void __imp__NetDll_XHttpOpen(PPCContext& __restrict ctx, uint8_t* base) { (void)base; hle_note(__FUNCTION__); ctx.r3.u64 = 0; }
void __imp__NetDll_XHttpOpenRequest(PPCContext& __restrict ctx, uint8_t* base) { (void)base; hle_note(__FUNCTION__); ctx.r3.u64 = 0; }
void __imp__NetDll_XHttpQueryHeaders(PPCContext& __restrict ctx, uint8_t* base) { (void)base; hle_note(__FUNCTION__); ctx.r3.u64 = 0; }
void __imp__NetDll_XHttpReadData(PPCContext& __restrict ctx, uint8_t* base) { (void)base; hle_note(__FUNCTION__); ctx.r3.u64 = 0; }
void __imp__NetDll_XHttpReceiveResponse(PPCContext& __restrict ctx, uint8_t* base) { (void)base; hle_note(__FUNCTION__); ctx.r3.u64 = 0; }
void __imp__NetDll_XHttpSendRequest(PPCContext& __restrict ctx, uint8_t* base) { (void)base; hle_note(__FUNCTION__); ctx.r3.u64 = 0; }
void __imp__NetDll_XHttpSetOption(PPCContext& __restrict ctx, uint8_t* base) { (void)base; hle_note(__FUNCTION__); ctx.r3.u64 = 0; }
void __imp__NetDll_XHttpSetStatusCallback(PPCContext& __restrict ctx, uint8_t* base) { (void)base; hle_note(__FUNCTION__); ctx.r3.u64 = 0; }
void __imp__NetDll_XHttpShutdown(PPCContext& __restrict ctx, uint8_t* base) { (void)base; hle_note(__FUNCTION__); ctx.r3.u64 = 0; }
void __imp__NetDll_XHttpStartup(PPCContext& __restrict ctx, uint8_t* base) { (void)base; hle_note(__FUNCTION__); ctx.r3.u64 = 0; }
void __imp__NetDll_XNetCleanup(PPCContext& __restrict ctx, uint8_t* base) { (void)base; hle_note(__FUNCTION__); ctx.r3.u64 = 0; }
void __imp__NetDll_XNetConnect(PPCContext& __restrict ctx, uint8_t* base) { (void)base; hle_note(__FUNCTION__); ctx.r3.u64 = 0; }
void __imp__NetDll_XNetCreateKey(PPCContext& __restrict ctx, uint8_t* base) { (void)base; hle_note(__FUNCTION__); ctx.r3.u64 = 0; }
void __imp__NetDll_XNetDnsLookup(PPCContext& __restrict ctx, uint8_t* base) { (void)base; hle_note(__FUNCTION__); ctx.r3.u64 = 0; }
void __imp__NetDll_XNetDnsRelease(PPCContext& __restrict ctx, uint8_t* base) { (void)base; hle_note(__FUNCTION__); ctx.r3.u64 = 0; }
void __imp__NetDll_XNetGetConnectStatus(PPCContext& __restrict ctx, uint8_t* base) { (void)base; hle_note(__FUNCTION__); ctx.r3.u64 = 0; }
void __imp__NetDll_XNetGetTitleXnAddr(PPCContext& __restrict ctx, uint8_t* base) { (void)base; hle_note(__FUNCTION__); ctx.r3.u64 = 0; }
void __imp__NetDll_XNetQosRelease(PPCContext& __restrict ctx, uint8_t* base) { (void)base; hle_note(__FUNCTION__); ctx.r3.u64 = 0; }
void __imp__NetDll_XNetQosServiceLookup(PPCContext& __restrict ctx, uint8_t* base) { (void)base; hle_note(__FUNCTION__); ctx.r3.u64 = 0; }
void __imp__NetDll_XNetRandom(PPCContext& __restrict ctx, uint8_t* base) { (void)base; hle_note(__FUNCTION__); ctx.r3.u64 = 0; }
void __imp__NetDll_XNetRegisterKey(PPCContext& __restrict ctx, uint8_t* base) { (void)base; hle_note(__FUNCTION__); ctx.r3.u64 = 0; }
void __imp__NetDll_XNetServerToInAddr(PPCContext& __restrict ctx, uint8_t* base) { (void)base; hle_note(__FUNCTION__); ctx.r3.u64 = 0; }
void __imp__NetDll_XNetStartup(PPCContext& __restrict ctx, uint8_t* base) { (void)base; hle_note(__FUNCTION__); ctx.r3.u64 = 0; }
void __imp__NetDll_XNetUnregisterInAddr(PPCContext& __restrict ctx, uint8_t* base) { (void)base; hle_note(__FUNCTION__); ctx.r3.u64 = 0; }
void __imp__NetDll_XNetUnregisterKey(PPCContext& __restrict ctx, uint8_t* base) { (void)base; hle_note(__FUNCTION__); ctx.r3.u64 = 0; }
void __imp__NetDll_XNetXnAddrToInAddr(PPCContext& __restrict ctx, uint8_t* base) { (void)base; hle_note(__FUNCTION__); ctx.r3.u64 = 0; }
void __imp__NetDll_XnpGetConfigStatus(PPCContext& __restrict ctx, uint8_t* base) { (void)base; hle_note(__FUNCTION__); ctx.r3.u64 = 0; }
void __imp__NetDll_XnpLogonGetStatus(PPCContext& __restrict ctx, uint8_t* base) { (void)base; hle_note(__FUNCTION__); ctx.r3.u64 = 0; }
void __imp__NetDll___WSAFDIsSet(PPCContext& __restrict ctx, uint8_t* base) { (void)base; hle_note(__FUNCTION__); ctx.r3.u64 = 0; }
void __imp__NetDll_accept(PPCContext& __restrict ctx, uint8_t* base) { (void)base; hle_note(__FUNCTION__); ctx.r3.u64 = 0; }
void __imp__NetDll_bind(PPCContext& __restrict ctx, uint8_t* base) { (void)base; hle_note(__FUNCTION__); ctx.r3.u64 = 0; }
void __imp__NetDll_closesocket(PPCContext& __restrict ctx, uint8_t* base) { (void)base; hle_note(__FUNCTION__); ctx.r3.u64 = 0; }
void __imp__NetDll_connect(PPCContext& __restrict ctx, uint8_t* base) { (void)base; hle_note(__FUNCTION__); ctx.r3.u64 = 0; }
void __imp__NetDll_getpeername(PPCContext& __restrict ctx, uint8_t* base) { (void)base; hle_note(__FUNCTION__); ctx.r3.u64 = 0; }
void __imp__NetDll_getsockname(PPCContext& __restrict ctx, uint8_t* base) { (void)base; hle_note(__FUNCTION__); ctx.r3.u64 = 0; }
void __imp__NetDll_inet_addr(PPCContext& __restrict ctx, uint8_t* base) { (void)base; hle_note(__FUNCTION__); ctx.r3.u64 = 0; }
void __imp__NetDll_ioctlsocket(PPCContext& __restrict ctx, uint8_t* base) { (void)base; hle_note(__FUNCTION__); ctx.r3.u64 = 0; }
void __imp__NetDll_listen(PPCContext& __restrict ctx, uint8_t* base) { (void)base; hle_note(__FUNCTION__); ctx.r3.u64 = 0; }
void __imp__NetDll_recv(PPCContext& __restrict ctx, uint8_t* base) { (void)base; hle_note(__FUNCTION__); ctx.r3.u64 = 0; }
void __imp__NetDll_recvfrom(PPCContext& __restrict ctx, uint8_t* base) { (void)base; hle_note(__FUNCTION__); ctx.r3.u64 = 0; }
void __imp__NetDll_select(PPCContext& __restrict ctx, uint8_t* base) { (void)base; hle_note(__FUNCTION__); ctx.r3.u64 = 0; }
void __imp__NetDll_send(PPCContext& __restrict ctx, uint8_t* base) { (void)base; hle_note(__FUNCTION__); ctx.r3.u64 = 0; }
void __imp__NetDll_sendto(PPCContext& __restrict ctx, uint8_t* base) { (void)base; hle_note(__FUNCTION__); ctx.r3.u64 = 0; }
void __imp__NetDll_setsockopt(PPCContext& __restrict ctx, uint8_t* base) { (void)base; hle_note(__FUNCTION__); ctx.r3.u64 = 0; }
void __imp__NetDll_socket(PPCContext& __restrict ctx, uint8_t* base) { (void)base; hle_note(__FUNCTION__); ctx.r3.u64 = 0; }
// Xbox 360: NTSTATUS NtAllocateVirtualMemory(PVOID* BaseAddress, SIZE_T* RegionSize,
//                                            ULONG AllocationType, ULONG Protect, ULONG ZeroBits)
// Both BaseAddress and RegionSize are in/out and live in guest (big-endian) memory.
void __imp__NtAllocateVirtualMemory(PPCContext& __restrict ctx, uint8_t* base) {
    hle_note(__FUNCTION__);
    uint32_t pBase = ctx.r3.u32, pSize = ctx.r4.u32;
    if (!pBase || !pSize) { ctx.r3.u64 = 0xC000000Dull; return; } // STATUS_INVALID_PARAMETER
    uint32_t want = gr32(base, pBase);
    uint32_t size = gr32(base, pSize);
    if (!size) size = 0x1000;
    size = (size + 0xFFFu) & ~0xFFFu;
    uint32_t got = 0;
    if (want) {
        got = heap_alloc_at(want, size); // honour a fixed address when we can
        if (!got) { ctx.r3.u64 = 0xC0000018ull; return; } // STATUS_CONFLICTING_ADDRESSES
    }
    if (!got) got = heap_alloc(size);
    if (!got) { ctx.r3.u64 = 0xC0000017ull; return; } // STATUS_NO_MEMORY
    { static std::atomic<int> n{0}; int k = n.fetch_add(1); if (k < 40 || want < 0x40000000u || got < 0x40000000u) { std::fprintf(stderr, "[VMALLOC #%d] lr=%08x want=%08x size=%08x got=%08x\n", k, (unsigned)ctx.lr, want, size, got); std::fflush(stderr); } }
    gw32(base, pBase, got);
    gw32(base, pSize, size);
    ctx.r3.u64 = 0; // STATUS_SUCCESS
}
void __imp__NtClearEvent(PPCContext& __restrict ctx, uint8_t* base) {
    hle_note(__FUNCTION__);
    auto o = ce_obj_by_handle(ctx.r3.u32);
    if (!o || o->kind != GKind::Event) { ctx.r3.u64 = 0xC0000008ull; return; }
    {
        std::lock_guard<std::mutex> lk(o->m);
        o->signaled = false;
        ce_store_state_locked(*o, base);
    }
    ctx.r3.u64 = 0;
}
void __imp__NtClose(PPCContext& __restrict ctx, uint8_t* base) {
    (void)base; hle_note(__FUNCTION__);
    uint32_t h = ctx.r3.u32;
    std::shared_ptr<GFile> f;
    {
        std::lock_guard<std::mutex> lk(g_fs_mu);
        auto it = g_files.find(h);
        if (it != g_files.end()) { f = it->second; g_files.erase(it); }
    }
    if (f) {
        std::lock_guard<std::mutex> lk(f->m);
        if (f->h != INVALID_HANDLE_VALUE) { CloseHandle(f->h); f->h = INVALID_HANDLE_VALUE; }
    } else {
        ce_unregister_handle(h);
    }
    ctx.r3.u64 = 0;
}
void __imp__NtCreateEvent(PPCContext& __restrict ctx, uint8_t* base) {
    hle_note(__FUNCTION__);
    uint32_t handle_ptr = ctx.r3.u32;
    uint32_t event_type = ctx.r5.u32;
    uint32_t initial_state = ctx.r6.u32;
    auto o = ce_make_obj(GKind::Event, 0, 0);
    o->manual_reset = (event_type == 0);
    o->signaled = initial_state != 0;
    ce_init_dispatch_header(*o, base, o->manual_reset ? 0 : 1);
    if (handle_ptr) gw32(base, handle_ptr, o->handle);
    ctx.r3.u64 = 0;
}
void __imp__NtCreateFile(PPCContext& __restrict ctx, uint8_t* base) {
    hle_note(__FUNCTION__);
    uint32_t handle_ptr = ctx.r3.u32;
    uint32_t desired_access = ctx.r4.u32;
    uint32_t oa = ctx.r5.u32;
    uint32_t iosb = ctx.r6.u32;
    uint32_t disposition = ctx.r10.u32;
    uint32_t create_options = gr32(base, ctx.r1.u32 + 0x54); // 9th arg on guest stack
    FsOpenResult r = ce_fs_open(base, oa, desired_access, disposition, create_options);
    if (iosb) { gw32(base, iosb + 0, r.status); gw32(base, iosb + 4, r.action); }
    if (handle_ptr) gw32(base, handle_ptr, r.handle);
    if (r.host.find("seqlog") != std::string::npos) {
        std::fprintf(stderr, "[FS] Create(SEQ) '%s' acc=%08x disp=%u opt=%x -> st=%08x h=%x\n",
            r.host.c_str(), desired_access, disposition, create_options, r.status, r.handle);
        std::fflush(stderr);
    }
    { static std::atomic<int> n{0}; if (n.fetch_add(1) < 120) {
        std::fprintf(stderr, "[FS] Create '%s' acc=%08x disp=%u opt=%x -> st=%08x h=%x\n",
            r.host.c_str(), desired_access, disposition, create_options, r.status, r.handle);
        std::fflush(stderr);
    } }
    ctx.r3.u64 = r.status;
}
void __imp__NtCreateMutant(PPCContext& __restrict ctx, uint8_t* base) {
    hle_note(__FUNCTION__);
    uint32_t handle_ptr = ctx.r3.u32;
    uint32_t initial_owner = ctx.r5.u32;
    // Mutant signal state: 1 = unowned (acquirable), 0 = owned.
    auto o = ce_make_obj(GKind::Mutant, initial_owner ? 0 : 1, 1);
    if (initial_owner) o->owner_tid = ce_cur_tid();
    ce_init_dispatch_header(*o, base, 2);
    if (handle_ptr) gw32(base, handle_ptr, o->handle);
    ctx.r3.u64 = 0;
}
void __imp__NtCreateSemaphore(PPCContext& __restrict ctx, uint8_t* base) {
    hle_note(__FUNCTION__);
    uint32_t handle_ptr = ctx.r3.u32;
    int32_t count = (int32_t)ctx.r5.u32;
    int32_t limit = (int32_t)ctx.r6.u32;
    auto o = ce_make_obj(GKind::Semaphore, count, limit);
    ce_init_dispatch_header(*o, base, 5);
    if (handle_ptr) gw32(base, handle_ptr, o->handle);
    ctx.r3.u64 = 0;
}
void __imp__NtDuplicateObject(PPCContext& __restrict ctx, uint8_t* base) { (void)base; hle_note(__FUNCTION__); ctx.r3.u64 = 0; }
void __imp__NtFlushBuffersFile(PPCContext& __restrict ctx, uint8_t* base) {
    hle_note(__FUNCTION__);
    auto f = ce_file_by_handle(ctx.r3.u32);
    if (f && f->h != INVALID_HANDLE_VALUE) {
        std::lock_guard<std::mutex> lk(f->m);
        FlushFileBuffers(f->h);
    }
    uint32_t iosb = ctx.r4.u32;
    if (iosb) { gw32(base, iosb + 0, 0); gw32(base, iosb + 4, 0); }
    ctx.r3.u64 = 0;
}
// NTSTATUS NtFreeVirtualMemory(PVOID* BaseAddress, SIZE_T* RegionSize, ULONG FreeType)
// Freed blocks go back to the guest heap free list (MEM_RELEASE style).
void __imp__NtFreeVirtualMemory(PPCContext& __restrict ctx, uint8_t* base) {
    hle_note(__FUNCTION__);
    uint32_t pBase = ctx.r3.u32;
    if (pBase) heap_free(gr32(base, pBase));
    ctx.r3.u64 = 0; // STATUS_SUCCESS
}
void __imp__NtOpenFile(PPCContext& __restrict ctx, uint8_t* base) {
    hle_note(__FUNCTION__);
    uint32_t handle_ptr = ctx.r3.u32;
    uint32_t desired_access = ctx.r4.u32;
    uint32_t oa = ctx.r5.u32;
    uint32_t iosb = ctx.r6.u32;
    uint32_t open_options = ctx.r7.u32;
    FsOpenResult r = ce_fs_open(base, oa, desired_access, 1, open_options);
    if (iosb) { gw32(base, iosb + 0, r.status); gw32(base, iosb + 4, r.action); }
    if (handle_ptr) gw32(base, handle_ptr, r.handle);
    if (r.host.find("seqlog") != std::string::npos) {
        std::fprintf(stderr, "[FS] Open(SEQ) '%s' acc=%08x opt=%x -> st=%08x h=%x\n",
            r.host.c_str(), desired_access, open_options, r.status, r.handle);
        std::fflush(stderr);
    }
    { static std::atomic<int> n{0}; if (n.fetch_add(1) < 60) {
        std::fprintf(stderr, "[FS] Open '%s' acc=%08x opt=%x -> st=%08x h=%x\n",
            r.host.c_str(), desired_access, open_options, r.status, r.handle);
        std::fflush(stderr);
    } }
    ctx.r3.u64 = r.status;
}
void __imp__NtQueryDirectoryFile(PPCContext& __restrict ctx, uint8_t* base) { (void)base; hle_note(__FUNCTION__); ctx.r3.u64 = 0; }
void __imp__NtQueryFullAttributesFile(PPCContext& __restrict ctx, uint8_t* base) {
    hle_note(__FUNCTION__);
    uint32_t oa = ctx.r3.u32;
    uint32_t info = ctx.r4.u32;
    uint32_t status = 0;
    FsPathRes pr = ce_resolve_guest(base, oa);
    std::string logpath = pr.is_stfs
        ? (std::string("<stfs:") + (pr.mount ? pr.mount->root_key : "?") + "\\" + pr.entry.full_lower + ">")
        : pr.host;
    if (pr.status != 0) {
        status = pr.status;
    } else if (pr.is_stfs) {
        if (info) {
            uint64_t size = pr.is_dir ? 0 : pr.entry.size;
            uint64_t alloc = (size + 0xFFFull) & ~0xFFFull;
            gw64(base, info + 0x00, 0);
            gw64(base, info + 0x08, 0);
            gw64(base, info + 0x10, 0);
            gw64(base, info + 0x18, 0);
            gw64(base, info + 0x20, alloc);
            gw64(base, info + 0x28, size);
            gw32(base, info + 0x30, pr.is_dir ? FILE_ATTRIBUTE_DIRECTORY : FILE_ATTRIBUTE_NORMAL);
            gw32(base, info + 0x34, 0);
        }
    } else {
        WIN32_FILE_ATTRIBUTE_DATA fad{};
        if (!GetFileAttributesExA(pr.host.c_str(), GetFileExInfoStandard, &fad)) {
            status = ce_win32_to_nt(GetLastError());
        } else if (info) {
            uint64_t size = ((uint64_t)fad.nFileSizeHigh << 32) | fad.nFileSizeLow;
            uint64_t alloc = (size + 0xFFFull) & ~0xFFFull;
            gw64(base, info + 0x00, ((uint64_t)fad.ftCreationTime.dwHighDateTime << 32) | fad.ftCreationTime.dwLowDateTime);
            gw64(base, info + 0x08, ((uint64_t)fad.ftLastAccessTime.dwHighDateTime << 32) | fad.ftLastAccessTime.dwLowDateTime);
            gw64(base, info + 0x10, ((uint64_t)fad.ftLastWriteTime.dwHighDateTime << 32) | fad.ftLastWriteTime.dwLowDateTime);
            gw64(base, info + 0x18, ((uint64_t)fad.ftLastWriteTime.dwHighDateTime << 32) | fad.ftLastWriteTime.dwLowDateTime);
            gw64(base, info + 0x20, alloc);
            gw64(base, info + 0x28, size);
            gw32(base, info + 0x30, fad.dwFileAttributes);
            gw32(base, info + 0x34, 0);
        }
    }
    { static std::atomic<int> n{0}; if (n.fetch_add(1) < 30) {
        std::fprintf(stderr, "[FS] Attr '%s' -> st=%08x\n", logpath.c_str(), status);
        std::fflush(stderr);
    } }
    ctx.r3.u64 = status;
}
void __imp__NtQueryInformationFile(PPCContext& __restrict ctx, uint8_t* base) {
    hle_note(__FUNCTION__);
    uint32_t fh = ctx.r3.u32;
    uint32_t iosb = ctx.r4.u32;
    uint32_t info = ctx.r5.u32;
    uint32_t info_len = ctx.r6.u32;
    uint32_t info_class = ctx.r7.u32;
    uint32_t status = 0, out_len = 0;
    auto f = ce_file_by_handle(fh);
    if (!f) {
        status = 0xC0000008u;
    } else {
        std::lock_guard<std::mutex> lk(f->m);
        FsMeta m;
        if (!ce_file_meta(*f, m)) status = 0xC0000001u;
        else if (info && info_len) {
            for (uint32_t i = 0; i < info_len; i += 4) {
                uint32_t remain = info_len - i;
                if (remain >= 4) gw32(base, info + i, 0);
            }
            switch (info_class) {
                case 4: // FileBasicInformation (40)
                    if (info_len < 40) { status = 0xC0000004u; break; }
                    gw64(base, info + 0, m.creation);
                    gw64(base, info + 8, m.access);
                    gw64(base, info + 16, m.write);
                    gw64(base, info + 24, m.change);
                    gw32(base, info + 32, m.attrs);
                    out_len = 40;
                    break;
                case 5: // FileStandardInformation (24)
                    if (info_len < 24) { status = 0xC0000004u; break; }
                    gw64(base, info + 0, m.alloc);
                    gw64(base, info + 8, m.size);
                    gw32(base, info + 16, 1);
                    base[info + 20] = 0;
                    base[info + 21] = m.is_dir ? 1 : 0;
                    out_len = 24;
                    break;
                case 6: // FileInternalInformation (8)
                    if (info_len < 8) { status = 0xC0000004u; break; }
                    gw64(base, info + 0, m.index);
                    out_len = 8;
                    break;
                case 14: // FilePositionInformation (8)
                    if (info_len < 8) { status = 0xC0000004u; break; }
                    gw64(base, info + 0, f->pos);
                    out_len = 8;
                    break;
                case 16: // FileModeInformation
                case 17: // FileAlignmentInformation
                case 32: // FileIoPriorityInformation
                    if (info_len < 4) { status = 0xC0000004u; break; }
                    gw32(base, info + 0, 0);
                    out_len = 4;
                    break;
                case 34: // FileNetworkOpenInformation (56)
                    if (info_len < 56) { status = 0xC0000004u; break; }
                    ce_fill_network_open_info(*f, m, base, info);
                    out_len = 56;
                    break;
                default: {
                    static std::atomic<int> n{0};
                    if (n.fetch_add(1) < 20) {
                        std::fprintf(stderr, "[FS] QueryInfo unsupported class=%u len=%u\n", info_class, info_len);
                        std::fflush(stderr);
                    }
                    status = 0xC0000003u; // STATUS_INVALID_INFO_CLASS
                    break;
                }
            }
        } else {
            status = 0xC0000004u; // INFO_LENGTH_MISMATCH
        }
    }
    if (iosb) { gw32(base, iosb + 0, status); gw32(base, iosb + 4, out_len); }
    ctx.r3.u64 = status;
}
// NTSTATUS NtQueryVirtualMemory(PVOID BaseAddress, PMEMORY_BASIC_INFORMATION info, ...)
// Fills the standard 28-byte NT MEMORY_BASIC_INFORMATION layout (32-bit).
void __imp__NtQueryVirtualMemory(PPCContext& __restrict ctx, uint8_t* base) {
    hle_note(__FUNCTION__);
    uint32_t addr = ctx.r3.u32, buf = ctx.r4.u32;
    if (!buf) { ctx.r3.u64 = 0xC000000Dull; return; } // STATUS_INVALID_PARAMETER
    uint32_t page = addr & ~0xFFFu;
    bool inHeap = false;
    uint32_t allocBase = 0;
    if (page >= HEAP_BASE && page < HEAP_END) { inHeap = true; allocBase = HEAP_BASE; }
    for (const GBlock& b : g_used_list) { // fixed addresses handed out outside the pool
        if (page >= b.base && page < (uint32_t)(b.base + b.size)) { inHeap = true; allocBase = b.base; break; }
    }
    bool inImage = (page >= 0x80000000u); // recomp image + func table + stack/TLS (committed up front)
    bool committed = inHeap || inImage;
    gw32(base, buf +  0, page);                                   // BaseAddress
    gw32(base, buf +  4, allocBase ? allocBase : (inImage ? 0x80000000u : page)); // AllocationBase
    gw32(base, buf +  8, committed ? 0x40u : 0x01u);              // AllocationProtect
    gw32(base, buf + 12, 0x1000u);                                // RegionSize
    gw32(base, buf + 16, committed ? 0x1000u : 0x10000u);         // State MEM_COMMIT / MEM_FREE
    gw32(base, buf + 20, committed ? 0x40u : 0x01u);              // Protect
    gw32(base, buf + 24, inHeap ? 0x20000u : (inImage ? 0x1000000u : 0u)); // Type MEM_PRIVATE/MEM_IMAGE
    ctx.r3.u64 = 0; // STATUS_SUCCESS
}
void __imp__NtQueryVolumeInformationFile(PPCContext& __restrict ctx, uint8_t* base) { (void)base; hle_note(__FUNCTION__); ctx.r3.u64 = 0; }
void __imp__NtQueueApcThread(PPCContext& __restrict ctx, uint8_t* base) { (void)base; hle_note(__FUNCTION__); ctx.r3.u64 = 0; }
void __imp__NtReadFile(PPCContext& __restrict ctx, uint8_t* base) {
    hle_note(__FUNCTION__);
    uint32_t fh = ctx.r3.u32;
    uint32_t event_handle = ctx.r4.u32;
    uint32_t iosb = ctx.r7.u32;
    uint32_t buffer = ctx.r8.u32;
    uint32_t length = ctx.r9.u32;
    uint32_t offset_ptr = ctx.r10.u32;
    uint32_t status = 0, got = 0;
    ce_commit_range(base, buffer, length);
    auto f = ce_file_by_handle(fh);
    if (!f) {
        status = 0xC0000008u;
    } else {
        std::lock_guard<std::mutex> lk(f->m);
        uint64_t off = offset_ptr ? gr64(base, offset_ptr) : f->pos;
        if (f->is_stfs) {
            uint32_t s2 = 0;
            ce_stfs_pread(*f, off, base + buffer, length, got, s2);
            status = s2;
            f->pos = off + got;
        } else {
            LARGE_INTEGER li; li.QuadPart = (LONGLONG)off;
            if (!SetFilePointerEx(f->h, li, nullptr, FILE_BEGIN)) {
                status = ce_win32_to_nt(GetLastError());
            } else {
                DWORD rd = 0;
                if (!ReadFile(f->h, base + buffer, length, &rd, nullptr)) {
                    status = ce_win32_to_nt(GetLastError());
                } else {
                    got = (uint32_t)rd;
                    f->pos = off + got;
                }
            }
        }
    }
    if (iosb) { gw32(base, iosb + 0, status); gw32(base, iosb + 4, got); }
    ce_signal_event_handle(base, event_handle);
    { static std::atomic<int> n{0}; if (n.fetch_add(1) < 60) {
        std::fprintf(stderr, "[FS] Read h=%x len=%u off=%llu -> st=%08x got=%u\n",
            fh, length, (unsigned long long)(offset_ptr ? gr64(base, offset_ptr) : (f ? f->pos : 0ULL)),
            status, got);
        std::fflush(stderr);
    } }
    ctx.r3.u64 = status;
}
void __imp__NtReadFileScatter(PPCContext& __restrict ctx, uint8_t* base) { (void)base; hle_note(__FUNCTION__); ctx.r3.u64 = 0; }
void __imp__NtReleaseMutant(PPCContext& __restrict ctx, uint8_t* base) {
    (void)base; hle_note(__FUNCTION__);
    auto o = ce_obj_by_handle(ctx.r3.u32);
    if (!o || o->kind != GKind::Mutant) { ctx.r3.u64 = 0xC0000008ull; return; }
    {
        std::lock_guard<std::mutex> lk(o->m);
        o->count = 1;
        o->owner_tid = 0;
        ce_store_state_locked(*o, base);
    }
    o->cv.notify_all();
    ctx.r3.u64 = 0;
}
void __imp__NtReleaseSemaphore(PPCContext& __restrict ctx, uint8_t* base) {
    hle_note(__FUNCTION__);
    static std::atomic<uint64_t> dbg{0};
    uint64_t dbgn = 0;
    if (ctx.r3.u32 == 0x130u) {
        dbgn = dbg.fetch_add(1) + 1;
        if (dbgn <= 3 || (dbgn % 1000000ULL) == 0) {
            std::fprintf(stderr, "[RELSE] tid=%u h=%x n=%u cnt=%llu lr=%08x\n", ce_cur_tid(), ctx.r3.u32, ctx.r4.u32,
                (unsigned long long)dbgn, (unsigned)ctx.lr);
            std::fflush(stderr);
        }
    }
    auto o = ce_obj_by_handle(ctx.r3.u32);
    if (!o || o->kind != GKind::Semaphore) { ctx.r3.u64 = 0xC0000008ull; return; }
    int32_t prev;
    {
        std::lock_guard<std::mutex> lk(o->m);
        prev = o->count;
        o->count += (int32_t)ctx.r4.u32;
        if (o->count > o->limit) o->count = o->limit;
        ce_store_state_locked(*o, base);
        dc_rel_sem.fetch_add(1, std::memory_order_relaxed);
    }
    if (ctx.r5.u32) gw32(base, ctx.r5.u32, (uint32_t)prev);
    o->cv.notify_all();
    ctx.r3.u64 = 0;
}
void __imp__NtResumeThread(PPCContext& __restrict ctx, uint8_t* base) {
    hle_note(__FUNCTION__);
    auto o = ce_obj_by_handle(ctx.r3.u32);
    if (!o || o->kind != GKind::Thread) { ctx.r3.u64 = 0xC0000008ull; return; }
    uint32_t prev;
    {
        std::lock_guard<std::mutex> lk(o->m);
        prev = (uint32_t)(o->suspend_count > 0 ? o->suspend_count : 0);
        if (o->suspend_count > 0) o->suspend_count--;
    }
    if (ctx.r4.u32) gw32(base, ctx.r4.u32, prev);
    o->cv.notify_all();
    ctx.r3.u64 = 0;
}
void __imp__NtSetEvent(PPCContext& __restrict ctx, uint8_t* base) {
    hle_note(__FUNCTION__);
    auto o = ce_obj_by_handle(ctx.r3.u32);
    if (!o || o->kind != GKind::Event) { ctx.r3.u64 = 0xC0000008ull; return; }
    uint32_t prev;
    {
        std::lock_guard<std::mutex> lk(o->m);
        prev = o->signaled ? 1 : 0;
        o->signaled = true;
        ce_store_state_locked(*o, base);
    }
    if (ctx.r4.u32) gw32(base, ctx.r4.u32, prev);
    o->cv.notify_all();
    ctx.r3.u64 = 0;
}
void __imp__NtSetInformationFile(PPCContext& __restrict ctx, uint8_t* base) {
    hle_note(__FUNCTION__);
    uint32_t fh = ctx.r3.u32;
    uint32_t iosb = ctx.r4.u32;
    uint32_t info = ctx.r5.u32;
    uint32_t info_len = ctx.r6.u32;
    uint32_t info_class = ctx.r7.u32;
    uint32_t status = 0, out_len = 0;
    auto f = ce_file_by_handle(fh);
    if (!f) {
        status = 0xC0000008u;
    } else {
        std::lock_guard<std::mutex> lk(f->m);
        switch (info_class) {
            case 13: // FileDispositionInformation
                out_len = 0;
                break;
            case 14: // FilePositionInformation
                if (info_len < 8) { status = 0xC0000004u; break; }
                f->pos = gr64(base, info);
                out_len = 8;
                break;
            case 16: // FileModeInformation
            case 32: // FileIoPriorityInformation
                out_len = 4;
                break;
            case 19: // FileAllocationInformation
                out_len = 8;
                break;
            case 20: { // FileEndOfFileInformation
                if (info_len < 8) { status = 0xC0000004u; break; }
                uint64_t eof = gr64(base, info);
                LARGE_INTEGER li; li.QuadPart = (LONGLONG)eof;
                if (!SetFilePointerEx(f->h, li, nullptr, FILE_BEGIN) || !SetEndOfFile(f->h)) {
                    status = ce_win32_to_nt(GetLastError());
                }
                out_len = 8;
                break;
            }
            default: {
                static std::atomic<int> n{0};
                if (n.fetch_add(1) < 20) {
                    std::fprintf(stderr, "[FS] SetInfo unsupported class=%u len=%u\n", info_class, info_len);
                    std::fflush(stderr);
                }
                status = 0xC0000003u;
                break;
            }
        }
    }
    if (iosb) { gw32(base, iosb + 0, status); gw32(base, iosb + 4, out_len); }
    ctx.r3.u64 = status;
}
void __imp__NtSignalAndWaitForSingleObjectEx(PPCContext& __restrict ctx, uint8_t* base) {
    hle_note(__FUNCTION__);
    auto sig = ce_obj_by_handle(ctx.r3.u32);
    auto w = ce_obj_by_handle(ctx.r4.u32);
    if (!sig || !w) { ctx.r3.u64 = 0xC0000008ull; return; }
    static thread_local unsigned long long sc = 0;
    sc++;
    bool d = (sc >= 20 && sc < 28);
    if (d) {
        std::fprintf(stderr, "[SIGW2] tid=%u n=%llu r3=%x r4=%x sig(k%d c%d s%d st=%x) w(k%d c%d s%d st=%x) r7=%x\n",
            ce_cur_tid(), sc, ctx.r3.u32, ctx.r4.u32,
            (int)sig->kind, sig->count, (int)sig->signaled, gr32(base, sig->guest_obj + 4),
            (int)w->kind, w->count, (int)w->signaled, gr32(base, w->guest_obj + 4), ctx.r7.u32);
    }
    {
        std::lock_guard<std::mutex> lk(sig->m);
        if (sig->kind == GKind::Event) sig->signaled = true;
        else if (sig->kind == GKind::Mutant) { sig->count = 1; sig->owner_tid = 0; }
        else if (sig->kind == GKind::Semaphore) { if (sig->count < sig->limit) sig->count++; dc_sig_sem.fetch_add(1, std::memory_order_relaxed); }
        else sig->signaled = true;
        ce_store_state_locked(*sig, base);
    }
    sig->cv.notify_all();
    auto sw_t0 = std::chrono::steady_clock::now();
    uint32_t wr = ce_wait_one(w, ce_timeout_ms(base, ctx.r7.u32), base);
    dc_sigwait_calls.fetch_add(1, std::memory_order_relaxed);
    if (std::chrono::steady_clock::now() - sw_t0 < std::chrono::milliseconds(1))
        dc_sigwait_fast.fetch_add(1, std::memory_order_relaxed);
    if (d) {
        std::fprintf(stderr, "[SIGW2] tid=%u n=%llu waitres=%x wcount=%d wstate=%x\n",
            ce_cur_tid(), sc, wr, w->count, gr32(base, w->guest_obj + 4));
        std::fflush(stderr);
    }
    ctx.r3.u64 = wr;
}
void __imp__NtWaitForMultipleObjectsEx(PPCContext& __restrict ctx, uint8_t* base) {
    hle_note(__FUNCTION__);
    uint32_t count = ctx.r3.u32;
    uint32_t handles_ptr = ctx.r4.u32;
    uint32_t wait_type = ctx.r5.u32;
    uint32_t timeout_ptr = ctx.r8.u32;
    if (count == 0 || count > 64) { ctx.r3.u64 = 0xC000000Dull; return; }
    std::vector<GObj*> objs;
    for (uint32_t i = 0; i < count; i++) {
        uint32_t h = gr32(base, handles_ptr + i * 4);
        auto o = ce_obj_by_handle(h);
        if (!o) { ctx.r3.u64 = 0xC0000008ull; return; }
        objs.push_back(o);
    }
    ctx.r3.u64 = ce_wait_multi(objs, wait_type != 0, ce_timeout_ms(base, timeout_ptr), base);
}
void __imp__NtWaitForSingleObjectEx(PPCContext& __restrict ctx, uint8_t* base) {
    hle_note(__FUNCTION__);
    auto o = ce_obj_by_handle(ctx.r3.u32);
    if (!o) { ctx.r3.u64 = 0xC0000008ull; return; }
    ctx.r3.u64 = ce_wait_one(o, ce_timeout_ms(base, ctx.r6.u32), base);
}
void __imp__NtWriteFile(PPCContext& __restrict ctx, uint8_t* base) {
    hle_note(__FUNCTION__);
    uint32_t fh = ctx.r3.u32;
    uint32_t event_handle = ctx.r4.u32;
    uint32_t iosb = ctx.r7.u32;
    uint32_t buffer = ctx.r8.u32;
    uint32_t length = ctx.r9.u32;
    uint32_t offset_ptr = ctx.r10.u32;
    uint32_t status = 0, wrote = 0;
    ce_commit_range(base, buffer, length);
    auto f = ce_file_by_handle(fh);
    if (!f) {
        status = 0xC0000008u;
    } else {
        std::lock_guard<std::mutex> lk(f->m);
        uint64_t off = offset_ptr ? gr64(base, offset_ptr) : f->pos;
        LARGE_INTEGER li; li.QuadPart = (LONGLONG)off;
        bool append_host = f->host_path.find("seqlog.txt") != std::string::npos && off == 0;
        if (!SetFilePointerEx(f->h, li, nullptr, append_host ? FILE_END : FILE_BEGIN)) {
            status = ce_win32_to_nt(GetLastError());
        } else {
            DWORD wr = 0;
            if (!WriteFile(f->h, base + buffer, length, &wr, nullptr)) {
                status = ce_win32_to_nt(GetLastError());
            } else {
                wrote = (uint32_t)wr;
                f->pos = off + wrote;
            }
        }
    }
    if (iosb) { gw32(base, iosb + 0, status); gw32(base, iosb + 4, wrote); }
    ce_signal_event_handle(base, event_handle);
    { static std::atomic<int> n{0}; if (n.fetch_add(1) < 30) {
        std::fprintf(stderr, "[FS] Write h=%x len=%u -> st=%08x wrote=%u\n", fh, length, status, wrote);
        std::fflush(stderr);
    } }
    ctx.r3.u64 = status;
}
void __imp__NtYieldExecution(PPCContext& __restrict ctx, uint8_t* base) {
    (void)base;
    tls_hle_stats.calls++;
    tls_hle_stats.last = "__imp__NtYieldExecution";
    tls_hle_stats.recent[tls_hle_stats.recent_pos++ & 15] = "__imp__NtYieldExecution";
    auto t0 = std::chrono::steady_clock::now();
    hle_sleep_us(1000);
    tls_hle_stats.nyield_calls++;
    tls_hle_stats.nyield_ns += (unsigned long long)std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now() - t0).count();
    ctx.r3.u64 = 0;
}
void __imp__ObCreateSymbolicLink(PPCContext& __restrict ctx, uint8_t* base) { (void)base; hle_note(__FUNCTION__); ctx.r3.u64 = 0; }
void __imp__ObDeleteSymbolicLink(PPCContext& __restrict ctx, uint8_t* base) { (void)base; hle_note(__FUNCTION__); ctx.r3.u64 = 0; }
void __imp__ObDereferenceObject(PPCContext& __restrict ctx, uint8_t* base) { (void)base; hle_note(__FUNCTION__); ctx.r3.u64 = 0; }
void __imp__ObLookupThreadByThreadId(PPCContext& __restrict ctx, uint8_t* base) {
    hle_note(__FUNCTION__);
    uint32_t tid = ctx.r3.u32;
    uint32_t out_ptr = ctx.r4.u32;
    uint32_t found = 0;
    {
        std::lock_guard<std::mutex> lk(g_obj_mu);
        for (auto& t : g_ce_threads) {
            if (t->tid == tid) { found = t->guest_obj; break; }
        }
    }
    if (!found) { ctx.r3.u64 = 0xC0000225ull; return; }
    if (out_ptr) gw32(base, out_ptr, found);
    ctx.r3.u64 = 0;
}
void __imp__ObOpenObjectByPointer(PPCContext& __restrict ctx, uint8_t* base) { (void)base; hle_note(__FUNCTION__); ctx.r3.u64 = 0; }
void __imp__ObReferenceObjectByHandle(PPCContext& __restrict ctx, uint8_t* base) {
    hle_note(__FUNCTION__);
    auto o = ce_obj_by_handle(ctx.r3.u32);
    if (!o) { ctx.r3.u64 = 0xC0000008ull; return; }
    if (ctx.r5.u32) gw32(base, ctx.r5.u32, o->guest_obj);
    ctx.r3.u64 = 0;
}
void __imp__RtlCaptureContext(PPCContext& __restrict ctx, uint8_t* base) { (void)base; hle_note(__FUNCTION__); ctx.r3.u64 = 0; }
void __imp__RtlCompareMemoryUlong(PPCContext& __restrict ctx, uint8_t* base) { (void)base; hle_note(__FUNCTION__); ctx.r3.u64 = 0; }
void __imp__RtlEnterCriticalSection(PPCContext& __restrict ctx, uint8_t* base) {
    (void)base; hle_note(__FUNCTION__);
    ce_cs_for(ctx.r3.u32).lock();
    ctx.r3.u64 = 0;
}
void __imp__RtlFillMemoryUlong(PPCContext& __restrict ctx, uint8_t* base) { (void)base; hle_note(__FUNCTION__); ctx.r3.u64 = 0; }
void __imp__RtlFreeAnsiString(PPCContext& __restrict ctx, uint8_t* base) { (void)base; hle_note(__FUNCTION__); ctx.r3.u64 = 0; }
void __imp__RtlImageXexHeaderField(PPCContext& __restrict ctx, uint8_t* base) { (void)base; hle_note(__FUNCTION__); ctx.r3.u64 = 0; }
void __imp__RtlInitAnsiString(PPCContext& __restrict ctx, uint8_t* base) {
    hle_note(__FUNCTION__);
    uint32_t dst = ctx.r3.u32, src = ctx.r4.u32;
    if (!dst) { ctx.r3.u64 = 0xC000000Dull; return; }
    if (!src) {
        *(uint16_t*)(base + dst + 0) = 0;
        *(uint16_t*)(base + dst + 2) = 0;
        gw32(base, dst + 4, 0);
    } else {
        uint32_t len = 0;
        while (len < 0xFFFF && base[src + len] != 0) len++;
        uint16_t l = (uint16_t)len, m = (uint16_t)(len + 1);
        *(uint16_t*)(base + dst + 0) = _byteswap_ushort(l);
        *(uint16_t*)(base + dst + 2) = _byteswap_ushort(m);
        gw32(base, dst + 4, src);
    }
    ctx.r3.u64 = 0;
}
void __imp__RtlInitUnicodeString(PPCContext& __restrict ctx, uint8_t* base) {
    hle_note(__FUNCTION__);
    uint32_t dst = ctx.r3.u32, src = ctx.r4.u32;
    if (!dst) { ctx.r3.u64 = 0xC000000Dull; return; }
    if (!src) {
        *(uint16_t*)(base + dst + 0) = 0;
        *(uint16_t*)(base + dst + 2) = 0;
        gw32(base, dst + 4, 0);
    } else {
        uint32_t units = 0;
        while (units < 0x7FFF) {
            uint16_t ch = (uint16_t)((base[src + units * 2] << 8) | base[src + units * 2 + 1]);
            if (!ch) break;
            units++;
        }
        uint16_t l = (uint16_t)(units * 2), m = (uint16_t)((units + 1) * 2);
        *(uint16_t*)(base + dst + 0) = _byteswap_ushort(l);
        *(uint16_t*)(base + dst + 2) = _byteswap_ushort(m);
        gw32(base, dst + 4, src);
    }
    ctx.r3.u64 = 0;
}
void __imp__RtlInitializeCriticalSection(PPCContext& __restrict ctx, uint8_t* base) {
    (void)base; hle_note(__FUNCTION__);
    (void)ce_cs_for(ctx.r3.u32);
    ctx.r3.u64 = 0;
}
void __imp__RtlInitializeCriticalSectionAndSpinCount(PPCContext& __restrict ctx, uint8_t* base) {
    (void)base; hle_note(__FUNCTION__);
    (void)ce_cs_for(ctx.r3.u32);
    ctx.r3.u64 = 0;
}
void __imp__RtlLeaveCriticalSection(PPCContext& __restrict ctx, uint8_t* base) {
    (void)base; hle_note(__FUNCTION__);
    ce_cs_for(ctx.r3.u32).unlock();
    ctx.r3.u64 = 0;
}
void __imp__RtlMultiByteToUnicodeN(PPCContext& __restrict ctx, uint8_t* base) { (void)base; hle_note(__FUNCTION__); ctx.r3.u64 = 0; }
void __imp__RtlNtStatusToDosError(PPCContext& __restrict ctx, uint8_t* base) {
    (void)base; hle_note(__FUNCTION__);
    uint32_t st = ctx.r3.u32;
    uint32_t dos = 0;
    if (st & 0x80000000u) {
        switch (st) {
        case 0xC000000Fu: dos = 2; break;   // STATUS_NO_SUCH_FILE
        case 0xC0000034u: dos = 2; break;   // STATUS_OBJECT_NAME_NOT_FOUND
        case 0xC000003Au: dos = 3; break;   // STATUS_OBJECT_PATH_NOT_FOUND
        case 0xC0000022u: dos = 5; break;   // STATUS_ACCESS_DENIED
        case 0xC0000035u: dos = 183; break; // STATUS_OBJECT_NAME_COLLISION
        case 0xC0000001u: dos = 31; break;  // STATUS_UNSUCCESSFUL
        case 0xC000000Du: dos = 87; break;  // STATUS_INVALID_PARAMETER
        case 0xC0000008u: dos = 6; break;   // STATUS_INVALID_HANDLE
        default: dos = 1; break;            // ERROR_INVALID_FUNCTION
        }
    }
    ctx.r3.u64 = dos;
}
void __imp__RtlRaiseException(PPCContext& __restrict ctx, uint8_t* base) { (void)base; hle_note(__FUNCTION__); ctx.r3.u64 = 0; }
void __imp__RtlTimeFieldsToTime(PPCContext& __restrict ctx, uint8_t* base) { (void)base; hle_note(__FUNCTION__); ctx.r3.u64 = 0; }
void __imp__RtlTimeToTimeFields(PPCContext& __restrict ctx, uint8_t* base) {
    hle_note(__FUNCTION__);
    uint32_t tptr = ctx.r3.u32, out = ctx.r4.u32;
    if (!tptr || !out) { ctx.r3.u64 = 0xC000000Dull; return; }
    uint64_t ft = gr64(base, tptr);
    uint64_t total_sec = ft / 10000000ULL;
    uint32_t ms = (uint32_t)((ft % 10000000ULL) / 10000ULL);
    uint64_t days = total_sec / 86400ULL;
    uint32_t rem = (uint32_t)(total_sec % 86400ULL);
    uint32_t hour = rem / 3600u, minute = (rem % 3600u) / 60u, sec = rem % 60u;
    int64_t unix_days = (int64_t)days - 134774;
    int64_t zz = unix_days + 719468;
    int64_t era = (zz >= 0 ? zz : zz - 146096) / 146097;
    uint32_t doe = (uint32_t)(zz - era * 146097);
    uint32_t yoe = (doe - doe / 1460u + doe / 36524u - doe / 146096u) / 365u;
    int64_t y = (int64_t)yoe + era * 400;
    uint32_t doy = doe - (365u * yoe + yoe / 4u - yoe / 100u);
    uint32_t mp = (5u * doy + 2u) / 153u;
    uint32_t d = doy - (153u * mp + 2u) / 5u + 1u;
    uint32_t m = mp + (mp < 10u ? 3u : (uint32_t)-9);
    y += (m <= 2u);
    int64_t wd = (unix_days + 4) % 7; // 1970-01-01 = Thursday, Sunday=0
    if (wd < 0) wd += 7;
    gw16(base, out + 0, (uint16_t)y);
    gw16(base, out + 2, (uint16_t)m);
    gw16(base, out + 4, (uint16_t)d);
    gw16(base, out + 6, (uint16_t)hour);
    gw16(base, out + 8, (uint16_t)minute);
    gw16(base, out + 10, (uint16_t)sec);
    gw16(base, out + 12, (uint16_t)ms);
    gw16(base, out + 14, (uint16_t)wd);
}
void __imp__RtlTryEnterCriticalSection(PPCContext& __restrict ctx, uint8_t* base) {
    (void)base; hle_note(__FUNCTION__);
    ctx.r3.u64 = ce_cs_for(ctx.r3.u32).try_lock() ? 1 : 0;
}
void __imp__RtlUnicodeStringToAnsiString(PPCContext& __restrict ctx, uint8_t* base) { (void)base; hle_note(__FUNCTION__); ctx.r3.u64 = 0; }
void __imp__RtlUnicodeToMultiByteN(PPCContext& __restrict ctx, uint8_t* base) { (void)base; hle_note(__FUNCTION__); ctx.r3.u64 = 0; }
void __imp__RtlUnwind(PPCContext& __restrict ctx, uint8_t* base) { (void)base; hle_note(__FUNCTION__); ctx.r3.u64 = 0; }
void __imp__Source(PPCContext& __restrict ctx, uint8_t* base) { (void)base; hle_note(__FUNCTION__); ctx.r3.u64 = 0; }
void __imp__Summary(PPCContext& __restrict ctx, uint8_t* base) { (void)base; hle_note(__FUNCTION__); ctx.r3.u64 = 0; }
void __imp__TU11(PPCContext& __restrict ctx, uint8_t* base) { (void)base; hle_note(__FUNCTION__); ctx.r3.u64 = 0; }
void __imp__Total(PPCContext& __restrict ctx, uint8_t* base) { (void)base; hle_note(__FUNCTION__); ctx.r3.u64 = 0; }
static void ce_w16(uint8_t* b, uint32_t a, uint16_t v) { b[a] = (uint8_t)(v >> 8); b[a + 1] = (uint8_t)(v & 0xFF); }
static void ce_video_mode(uint8_t* base, uint32_t p) {
    if (!p) return;
    for (int i = 0; i < 48; i += 4) gw32(base, p + i, 0);
    gw32(base, p + 0, 1280); gw32(base, p + 4, 720);
    gw32(base, p + 12, 1); gw32(base, p + 16, 1);
    gw32(base, p + 20, 0x42700000u); gw32(base, p + 24, 1);
    gw32(base, p + 28, 0x8A); gw32(base, p + 32, 1);
}

// ===========================================================================
// GPU / D3D9 seam: ring consumer, vblank interrupt, command processor.
// The title statically links D3D9, which talks to the GPU through the Xenos
// register aperture (plain memory at 0x7FC80000), a primary ring buffer and the
// Vd* imports.  We stand in for the GPU: consume PM4 packets from the ring,
// honour scratch write-backs / waits / events / interrupts, and raise the
// 60 Hz vblank interrupt the D3D9 swap handshake depends on.
// ===========================================================================
static constexpr uint32_t GPU_REG_BASE          = 0x7FC80000u;
static constexpr uint32_t GPU_REG_COUNT         = 0x5003u;
static constexpr uint32_t GPU_CP_RB_WPTR        = GPU_REG_BASE + 0x714u;   // register 0x1C5
static constexpr uint32_t GPU_DISPLAY_STATUS    = GPU_REG_BASE + 0x6544u;  // register 0x1951? display status
static constexpr uint32_t GPU_SCRATCH_UMSK      = 0x1DCu;
static constexpr uint32_t GPU_SCRATCH_ADDR      = 0x1DDu;
static constexpr uint32_t GPU_SCRATCH_REG0      = 0x578u;
static constexpr uint32_t GPU_COHER_STATUS_HOST = 0x0A31u;
static constexpr uint32_t GPU_RB_SAMPLE_COUNT_ADDR = 0x2325u;

static thread_local int t_gpu_dbg = 0;
static thread_local uint32_t t_gpu_cur_op = 0xFFFFFFFFu;
static std::atomic<uint32_t> g_watch_sp_phys{0};
static uint32_t g_sp_lastval[32] = {};
static std::atomic<int> g_sp_writes{0};
static constexpr uint32_t kConstBaseAlu     = 0x4000u;
static constexpr uint32_t kConstBaseFetch   = 0x4800u;
static constexpr uint32_t kConstBaseBool    = 0x4900u;
static constexpr uint32_t kConstBaseLoop    = 0x4908u;
static constexpr uint32_t kConstBaseRegs    = 0x2000u;
static const uint32_t kConstWindows[5] = {
    kConstBaseAlu, kConstBaseFetch, kConstBaseBool, kConstBaseLoop, kConstBaseRegs
};

// A guest virtual address -> console physical address, matching the sequence
// the title inlines around its Vd* calls and what MmGetPhysicalAddress returns.
static inline uint32_t gpu_va_to_phys(uint32_t va) {
    return (va & 0x1FFFFFFFu) + ((((va >> 20) + 0x200u) & 0x1000u));
}
static bool gpu_heap_covers(uint32_t va) {
    std::lock_guard<std::recursive_mutex> lk(g_heap_mu);
    for (const auto& b : g_used_list) {
        if (va >= b.base && uint64_t(va) < uint64_t(b.base) + b.size) return true;
    }
    return false;
}
// Physical address -> the guest virtual address where this harness stores the
// bytes (heap window 0x40000000+, or the image/stack window 0x80000000+).
static uint32_t gpu_phys_to_guest(uint32_t phys) {
    uint32_t p = phys & 0x1FFFFFFFu;
    uint32_t heap_va = 0x40000000u + p;
    if (gpu_heap_covers(heap_va)) return heap_va;
    uint32_t high_va = 0x80000000u + p;
    if (high_va >= 0x80000000u && high_va < 0x86000000u) return high_va;
    return heap_va;
}
static inline void gpu_write_phys(uint8_t* base, uint32_t phys, uint32_t value) {
    uint32_t va = gpu_phys_to_guest(phys & ~3u);
    {
        uint32_t wp = g_watch_sp_phys.load(std::memory_order_relaxed);
        uint32_t pa = phys & ~3u;
        if (wp && pa >= wp && pa < wp + 0x80u) {
            uint32_t off = pa - wp;
            uint32_t slot = off >> 2;
            if (slot < 32 && g_sp_lastval[slot] != value) {
                g_sp_lastval[slot] = value;
                int n = g_sp_writes.fetch_add(1, std::memory_order_relaxed);
                if (n < 8000) {
                    std::fprintf(stderr, "[SPWR] off=%02x val=%08x op=%02x n=%d\n", off, value, t_gpu_cur_op, n);
                    std::fflush(stderr);
                }
            }
        }
    }
    if (t_gpu_dbg && (phys & ~3u) >= 0x01bc8000u && (phys & ~3u) < 0x01bc8040u)
        std::fprintf(stderr, "[GPU]   PHYS_WRITE %08x = %08x (va %08x)\n", phys & ~3u, value, va);
    if (false && ((va >= 0x40009200u && va < 0x4000f400u) ||
        (va >= 0x41b00000u && va < 0x42000000u))) {
        std::fprintf(stderr, "[GPUMEM] phys=%08x va=%08x off=%u val=%08x\n", phys & ~3u, va, va - 0x40009200u, value);
        std::fflush(stderr);
    }
    gw32(base, va, value);
}
static inline uint32_t gpu_endian_swap(uint32_t value, uint32_t endian) {
    switch (endian & 3u) {
        case 1: return ((value << 8) & 0xFF00FF00u) | ((value >> 8) & 0x00FF00FFu);
        case 2: return _byteswap_ulong(value);
        case 3: return (value >> 16) | (value << 16);
        default: return value;
    }
}
// Xenia's GPU memory write: GPU-swap by the address' low bits, store host-endian.
// Guest big-endian sees the byte-swapped host word.
static inline void gpu_store_phys_endian(uint8_t* base, uint32_t address, uint32_t value) {
    uint32_t data = gpu_endian_swap(value, address & 3u);
    gpu_write_phys(base, address & ~3u, _byteswap_ulong(data));
}
static inline uint32_t gpu_read_phys_raw(uint8_t* base, uint32_t phys) {
    uint32_t va = gpu_phys_to_guest(phys & ~3u);
    uint32_t raw = 0;
    std::memcpy(&raw, base + va, 4);
    return raw;
}

struct GpuState {
    std::atomic<uint32_t> ring_base_virt{0};
    std::atomic<uint32_t> ring_mask{0};
    std::atomic<uint32_t> ring_read{0};
    std::atomic<uint32_t> writeback_virt{0};
    std::atomic<uint32_t> callback{0};
    std::atomic<uint32_t> context{0};
    std::mutex cb_mu;
    std::mutex start_mu;
    bool started = false;
    std::atomic<uint32_t> swaps{0};
    std::atomic<uint32_t> vblanks{0};
    std::atomic<uint32_t> batches{0};
    std::atomic<uint32_t> interrupts{0};
    uint32_t regs[GPU_REG_COUNT]{};
    uint64_t bin_mask = 0xFFFFFFFFull;
    uint64_t bin_select = 0xFFFFFFFFull;
};
static GpuState g_gpu;

static uint32_t gpu_reg_or_ap(uint8_t* base, uint32_t index) {
    if (index < GPU_REG_COUNT) {
        uint32_t v = g_gpu.regs[index];
        if (v) return v;
    }
    if (index < 0x8000u) return gr32(base, GPU_REG_BASE + index * 4u);
    return 0;
}
static void gpu_write_reg(uint8_t* base, uint32_t index, uint32_t value) {
    if (index >= GPU_REG_COUNT) return;
    g_gpu.regs[index] = value;
    gw32(base, GPU_REG_BASE + index * 4u, value);
    if (t_gpu_dbg && ((index >= GPU_SCRATCH_REG0 && index <= GPU_SCRATCH_REG0 + 7u) ||
                      index == GPU_SCRATCH_UMSK || index == GPU_SCRATCH_ADDR))
        std::fprintf(stderr, "[GPU]   REG %03x = %08x\n", index, value);

    if (index >= GPU_SCRATCH_REG0 && index <= GPU_SCRATCH_REG0 + 7u) {
        uint32_t n = index - GPU_SCRATCH_REG0;
        uint32_t umsk = gpu_reg_or_ap(base, GPU_SCRATCH_UMSK);
        if (umsk & (1u << n)) {
            uint32_t dst = gpu_reg_or_ap(base, GPU_SCRATCH_ADDR);
            if (dst) gpu_write_phys(base, dst + n * 4u, value);
        }
        return;
    }
    if (index == GPU_SCRATCH_UMSK) {
        uint32_t dst = gpu_reg_or_ap(base, GPU_SCRATCH_ADDR);
        if (dst) {
            for (uint32_t n = 0; n < 8; n++)
                if (value & (1u << n)) gpu_write_phys(base, dst + n * 4u, g_gpu.regs[GPU_SCRATCH_REG0 + n]);
        }
        return;
    }
    if (index == GPU_SCRATCH_ADDR) {
        uint32_t umsk = gpu_reg_or_ap(base, GPU_SCRATCH_UMSK);
        if (value && umsk) {
            for (uint32_t n = 0; n < 8; n++)
                if (umsk & (1u << n)) gpu_write_phys(base, value + n * 4u, g_gpu.regs[GPU_SCRATCH_REG0 + n]);
        }
        return;
    }
}

// A fresh guest-side execution context for our two synthetic hardware threads
// (vblank and ring consumer).  Each has its own KPCR and 64 KB stack.
struct GpuThreadState {
    ThreadLocalState tls{};
    uint32_t pcr = 0;
    uint32_t kth = 0;
    uint32_t stack = 0;
    static constexpr uint32_t kStackSize = 0x40000u;
};
static void gpu_thread_init(uint8_t* base, GpuThreadState& ts) {
    uint32_t pcr = heap_alloc(0x400);
    uint32_t tlsb = heap_alloc(0x1000);
    uint32_t kth = heap_alloc(0x400);
    uint32_t stk = heap_alloc(GpuThreadState::kStackSize);
    gw32(base, pcr + 0x00, tlsb);
    gw32(base, pcr + 0x30, pcr);
    gw32(base, pcr + 0x70, stk + GpuThreadState::kStackSize);
    gw32(base, pcr + 0x100, kth);
    base[pcr + 0x10C] = 0;
    ts.pcr = pcr;
    ts.kth = kth;
    ts.stack = stk;
    ts.tls.tid = g_ce_next_tid.fetch_add(1);
    ts.tls.base = base;
    ts.tls.pcr = pcr;
    ts.tls.guest_obj = kth;
    ts.tls.ctx = nullptr;
    ts.tls.is_main = false;
    tls_cur = &ts.tls;
}
static void gpu_raise_cb(uint8_t* base, GpuThreadState& ts, uint32_t source, uint32_t context, uint8_t cpu) {
    uint32_t cb = g_gpu.callback.load(std::memory_order_acquire);
    if (!cb) return;
    PPCFunc* fn = PPC_LOOKUP_FUNC(base, cb);
    if (!fn) return;
    base[ts.pcr + 0x10C] = cpu;
    PPCContext ctx{};
    ctx.r1.u64 = ((uint64_t)ts.stack + GpuThreadState::kStackSize - 0x100u) & ~0xFULL;
    ctx.r13.u64 = ts.pcr;
    ctx.lr = 0;
    ctx.r3.u64 = source;
    ctx.r4.u64 = context;
    ts.tls.ctx = &ctx;
    fn(ctx, base);
    ts.tls.ctx = nullptr;
}

// ---- DPC dispatcher (deferred procedure calls from guest drivers) ---------
struct DpcJob {
    uint32_t dpc, routine, context, arg1, arg2;
};
static std::mutex g_dpc_mu;
static std::condition_variable g_dpc_cv;
static std::deque<DpcJob> g_dpc_q;
static bool g_dpc_started = false;

static void dpc_worker_main(uint8_t* base) {
    GpuThreadState ts;
    gpu_thread_init(base, ts);
    for (;;) {
        DpcJob j{};
        {
            std::unique_lock<std::mutex> lk(g_dpc_mu);
            g_dpc_cv.wait(lk, [] { return !g_dpc_q.empty(); });
            j = g_dpc_q.front();
            g_dpc_q.pop_front();
        }
        PPCFunc* fn = PPC_LOOKUP_FUNC(base, j.routine);
        if (!fn) continue;
        PPCContext ctx{};
        ctx.r1.u64 = ((uint64_t)ts.stack + GpuThreadState::kStackSize - 0x100u) & ~0xFULL;
        ctx.r13.u64 = ts.pcr;
        ctx.lr = 0;
        ctx.r3.u64 = j.dpc;
        ctx.r4.u64 = j.context;
        ctx.r5.u64 = j.arg1;
        ctx.r6.u64 = j.arg2;
        ts.tls.ctx = &ctx;
        fn(ctx, base);
        ts.tls.ctx = nullptr;
    }
}

static void hle_dpc_queue(uint8_t* base, uint32_t dpc, uint32_t routine,
                          uint32_t context, uint32_t arg1, uint32_t arg2) {
    if (!base) base = g_hle_base;
    if (!base || !routine) return;
    {
        std::lock_guard<std::mutex> lk(g_dpc_mu);
        g_dpc_q.push_back(DpcJob{dpc, routine, context, arg1, arg2});
        if (!g_dpc_started) {
            g_dpc_started = true;
            uint8_t* b = base;
            std::thread([b]() { dpc_worker_main(b); }).detach();
        }
    }
    g_dpc_cv.notify_one();
}

// ---- PM4 command processor ------------------------------------------------
enum : uint32_t {
    PM4_NOP = 0x10, PM4_REG_RMW = 0x21, PM4_DRAW_INDX = 0x22, PM4_VIZ_QUERY = 0x23,
    PM4_WAIT_FOR_IDLE = 0x26, PM4_IM_LOAD = 0x27, PM4_IM_LOAD_IMMEDIATE = 0x2B,
    PM4_SET_CONSTANT = 0x2D, PM4_LOAD_ALU_CONSTANT = 0x2F, PM4_DRAW_INDX_2 = 0x36,
    PM4_INDIRECT_BUFFER_PFD = 0x37, PM4_INVALIDATE_STATE = 0x3B, PM4_WAIT_REG_MEM = 0x3C,
    PM4_MEM_WRITE = 0x3D, PM4_REG_TO_MEM = 0x3E, PM4_INDIRECT_BUFFER = 0x3F,
    PM4_COND_WRITE = 0x45, PM4_EVENT_WRITE = 0x46, PM4_ME_INIT = 0x48,
    PM4_SET_BIN_MASK = 0x50, PM4_SET_BIN_SELECT = 0x51, PM4_INTERRUPT = 0x54,
    PM4_SET_CONSTANT2 = 0x55, PM4_EVENT_WRITE_SHD = 0x58, PM4_EVENT_WRITE_CFL = 0x59,
    PM4_EVENT_WRITE_EXT = 0x5A, PM4_EVENT_WRITE_ZPD = 0x5B, PM4_CONTEXT_UPDATE = 0x5E,
    PM4_SET_BIN_MASK_LO = 0x60, PM4_SET_BIN_MASK_HI = 0x61,
    PM4_SET_BIN_SELECT_LO = 0x62, PM4_SET_BIN_SELECT_HI = 0x63, PM4_XE_SWAP = 0x64,
};
static bool gpu_pm4_known(uint32_t op) {
    switch (op) {
        case PM4_NOP: case PM4_REG_RMW: case PM4_DRAW_INDX: case PM4_VIZ_QUERY:
        case PM4_WAIT_FOR_IDLE: case PM4_IM_LOAD: case PM4_IM_LOAD_IMMEDIATE:
        case PM4_SET_CONSTANT: case PM4_LOAD_ALU_CONSTANT: case PM4_DRAW_INDX_2:
        case PM4_INDIRECT_BUFFER_PFD: case PM4_INVALIDATE_STATE: case PM4_WAIT_REG_MEM:
        case PM4_MEM_WRITE: case PM4_REG_TO_MEM: case PM4_INDIRECT_BUFFER:
        case PM4_COND_WRITE: case PM4_EVENT_WRITE: case PM4_ME_INIT: case PM4_SET_BIN_MASK:
        case PM4_SET_BIN_SELECT: case PM4_INTERRUPT: case PM4_SET_CONSTANT2:
        case PM4_EVENT_WRITE_SHD: case PM4_EVENT_WRITE_CFL: case PM4_EVENT_WRITE_EXT:
        case PM4_EVENT_WRITE_ZPD: case PM4_CONTEXT_UPDATE: case PM4_SET_BIN_MASK_LO:
        case PM4_SET_BIN_MASK_HI: case PM4_SET_BIN_SELECT_LO: case PM4_SET_BIN_SELECT_HI:
        case PM4_XE_SWAP:
            return true;
        default: return false;
    }
}

struct GpuSource {
    uint32_t base = 0;
    uint32_t index = 0;
    uint32_t wrap_mask = 0;
    uint32_t remaining = 0;
    uint32_t next(uint8_t* mem) {
        uint32_t i = wrap_mask ? (index & wrap_mask) : index;
        index++;
        if (remaining) remaining--;
        return gr32(mem, base + i * 4u);
    }
    void skip(uint8_t* mem, uint32_t n) {
        for (uint32_t i = 0; i < n && remaining; i++) (void)next(mem);
    }
    uint32_t addr_of(uint32_t at) const {
        return base + (wrap_mask ? (at & wrap_mask) : at) * 4u;
    }
};

static bool gpu_wait_matches(uint32_t info, uint32_t value, uint32_t reference, uint32_t mask) {
    value &= mask;
    switch (info & 7u) {
        case 1: return value < reference;
        case 2: return value <= reference;
        case 3: return value == reference;
        case 4: return value != reference;
        case 5: return value >= reference;
        case 6: return value > reference;
        case 7: return true;
        default: return false;
    }
}
static uint32_t gpu_wait_read(uint8_t* base, bool memory, uint32_t address) {
    if (!memory) return gpu_reg_or_ap(base, address);
    uint32_t raw = gpu_read_phys_raw(base, address);
    switch (address & 3u) {
        case 1: return ((raw & 0x00FF00FFu) << 8) | ((raw >> 8) & 0x00FF00FFu);
        case 2: return _byteswap_ulong(raw);
        case 3: return (raw << 16) | (raw >> 16);
        default: return raw;
    }
}
static void gpu_wait_reg_mem(uint8_t* base, uint32_t info, uint32_t address,
                             uint32_t reference, uint32_t mask) {
    const bool memory = (info & 0x10u) != 0;
    if (!memory && address == GPU_COHER_STATUS_HOST) {
        uint32_t v = gpu_reg_or_ap(base, address) & 0x7FFFFFFFu;
        gpu_write_reg(base, address, v);
    }
    auto matches = [&]() -> bool {
        return gpu_wait_matches(info, gpu_wait_read(base, memory, address), reference, mask);
    };
    if (t_gpu_dbg) {
        std::fprintf(stderr, "[GPU]   WAIT_REG_MEM mem=%d addr=%08x ref=%08x mask=%08x info=%x cur=%08x\n",
            (int)memory, address, reference, mask, info, gpu_wait_read(base, memory, address));
        std::fflush(stderr);
    }
    if (matches()) return;
    auto start = std::chrono::steady_clock::now();
    bool ok = false;
    while (std::chrono::steady_clock::now() - start < std::chrono::milliseconds(50)) {
        std::this_thread::sleep_for(std::chrono::microseconds(50));
        if (matches()) { ok = true; break; }
    }
    if (!ok) {
        static std::atomic<int> n{0};
        if (n.fetch_add(1) < 12) {
            std::fprintf(stderr, "[GPU] WAIT_REG_MEM timeout mem=%d addr=%08x ref=%08x mask=%08x info=%x cur=%08x\n",
                (int)memory, address, reference, mask, info, gpu_wait_read(base, memory, address));
            std::fflush(stderr);
        }
    }
}
static void gpu_execute_source(uint8_t* mem, GpuThreadState& ts, GpuSource& s, int depth);
static void gpu_raise_cp_interrupt(uint8_t* base, GpuThreadState& ts, uint32_t cpu_mask) {
    if (t_gpu_dbg) { std::fprintf(stderr, "[GPU]   INTERRUPT cpu_mask=%x\n", cpu_mask); std::fflush(stderr); }
    uint32_t context = g_gpu.context.load(std::memory_order_acquire);
    {
        static std::atomic<int> ilog{0};
        if (ilog.fetch_add(1) < 40) {
            uint32_t p = (context + 11028u) ? gr32(base, context + 11028u) : 0;
            std::fprintf(stderr, "[CPINT] mask=%x ctx=%08x p=%08x p16=%08x p20=%08x 16952=%x 16960=%x 16968=%x 16972=%x 16976=%x 17112=%x c24392=%08x c24584=%x c14000=%x c12284=%x c21944=%08x c14012=%08x c11069=%02x c11070=%02x\n",
                cpu_mask, context, p, p ? gr32(base, p + 16u) : 0, p ? gr32(base, p + 20u) : 0,
                gr32(base, context + 16952u), gr32(base, context + 16960u), gr32(base, context + 16968u),
                gr32(base, context + 16972u), gr32(base, context + 16976u), gr32(base, context + 17112u),
                gr32(base, context + 24392u), gr32(base, context + 24584u), gr32(base, context + 14000u),
                gr32(base, context + 12284u), gr32(base, context + 21944u), gr32(base, context + 14012u),
                (unsigned)base[context + 11069u], (unsigned)base[context + 11070u]);
            std::fflush(stderr);
        }
    }
    for (uint32_t n = 0; n < 6; n++) {
        if (cpu_mask & (1u << n)) {
            std::lock_guard<std::mutex> lk(g_gpu.cb_mu);
            gpu_raise_cb(base, ts, 1, context, (uint8_t)n);
        }
    }
    g_gpu.interrupts.fetch_add(1, std::memory_order_relaxed);
}
static void gpu_execute_type3(uint8_t* base, GpuThreadState& ts, GpuSource& s,
                              uint32_t header, uint32_t payload, int depth) {
    const uint32_t opcode = (header >> 8) & 0x7Fu;
    const uint32_t before = s.remaining;
    {
        static std::atomic<int> p4n{0};
        if (false && g_gpu.batches.load() <= 4 && p4n.fetch_add(1, std::memory_order_relaxed) < 600) {
            std::fprintf(stderr, "[PM4] b=%u d=%d op=%02x hdr=%08x n=%u idx=%u:",
                g_gpu.batches.load(), depth, opcode, header, payload, s.index);
            uint32_t m = s.wrap_mask ? s.wrap_mask : 0xFFFFFFFFu;
            for (uint32_t k = 0; k < payload && k < 12; k++)
                std::fprintf(stderr, " %08x", gr32(base, s.base + ((s.index + k) & m) * 4u));
            std::fprintf(stderr, "\n");
            std::fflush(stderr);
        }
    }
    if (t_gpu_dbg) { std::fprintf(stderr, "[GPU]   op=%02x hdr=%08x payload=%u\n", opcode, header, payload); std::fflush(stderr); }

    if (opcode == PM4_INDIRECT_BUFFER || opcode == PM4_INDIRECT_BUFFER_PFD) {
        if (payload >= 2) {
            uint32_t address = s.next(base);
            uint32_t size = s.next(base) & 0xFFFFFu;
            if (size && (address & 0x1Fu) == 0 && size <= (16u << 10) && depth <= 4) {
                uint32_t va = gpu_phys_to_guest(address & ~3u);
                if (!t_gpu_dbg && g_gpu.batches.load() <= 8) {
                    static std::atomic<int> ibn2{0};
                    if (ibn2.fetch_add(1) < 60) {
                        std::fprintf(stderr, "[GPU] IB batch=%u depth=%d phys=%08x va=%08x size=%u\n", g_gpu.batches.load(), depth, address, va, size);
                        if ((g_gpu.batches.load() == 1 && size < 400) ||
                            (g_gpu.batches.load() == 3 && size > 100 && size < 400)) {
                            std::fprintf(stderr, "[GPU]   FULLWORDS:");
                            for (uint32_t k = 0; k < size; k++) std::fprintf(stderr, " %08x", gr32(base, va + k * 4u));
                            std::fprintf(stderr, "\n");
                        }
                        std::fflush(stderr);
                    }
                }
                if (t_gpu_dbg) {
                    static int ibn = 0;
                    if (ibn++ < 40) {
                        std::fprintf(stderr, "[GPU]   IB depth=%d phys=%08x va=%08x size=%u words:", depth, address, va, size);
                        for (uint32_t k = 0; k < size && k < 24; k++) std::fprintf(stderr, " %08x", gr32(base, va + k * 4u));
                        std::fprintf(stderr, "\n");
                        std::fflush(stderr);
                    }
                }
                GpuSource ib{ va, 0, 0, size };
                gpu_execute_source(base, ts, ib, depth + 1);
            } else if (size) {
                static std::atomic<int> n{0};
                if (n.fetch_add(1) < 8) {
                    std::fprintf(stderr, "[GPU] indirect ignored addr=%08x size=%u depth=%d\n", address, size, depth);
                    std::fflush(stderr);
                }
            }
        }
    } else if (opcode == PM4_MEM_WRITE) {
        if (payload >= 1) {
            uint32_t address = s.next(base);
            for (uint32_t i = 1; i < payload; i++) {
                uint32_t value = s.next(base);
                gpu_store_phys_endian(base, address + (i - 1) * 4u, value);
            }
        }
    } else if (opcode == PM4_REG_TO_MEM) {
        if (payload >= 2) {
            uint32_t reg = s.next(base) & 0xFFFFu;
            uint32_t address = s.next(base);
            gpu_store_phys_endian(base, address, gpu_reg_or_ap(base, reg));
        }
    } else if (opcode == PM4_COND_WRITE) {
        if (payload >= 6) {
            uint32_t mode = s.next(base);
            uint32_t poll = s.next(base);
            uint32_t ref = s.next(base);
            uint32_t mask = s.next(base);
            uint32_t address = s.next(base);
            uint32_t value = s.next(base);
            uint32_t cur = gpu_wait_read(base, (mode & 0x10u) != 0, poll);
            bool matched = gpu_wait_matches(mode, cur, ref, mask);
            if (t_gpu_dbg)
                std::fprintf(stderr, "[GPU]   COND_WRITE mode=%x poll=%08x ref=%08x mask=%08x cur=%08x match=%d addr=%08x val=%08x\n",
                    mode, poll, ref, mask, cur, (int)matched, address, value);
            if (matched) {
                if (mode & 0x100u) gpu_store_phys_endian(base, address, value);
                else gpu_write_reg(base, address, value);
            }
        }
    } else if (opcode == PM4_EVENT_WRITE_SHD) {
        if (payload >= 3) {
            uint32_t initiator = s.next(base);
            uint32_t address = s.next(base);
            uint32_t value = s.next(base);
            if (initiator >> 31) value = g_gpu.swaps.load(std::memory_order_relaxed);
            if (t_gpu_dbg) { std::fprintf(stderr, "[GPU]   EVENT_WRITE_SHD addr=%08x val=%08x\n", address, value); std::fflush(stderr); }
            gpu_store_phys_endian(base, address, value);
        }
    } else if (opcode == PM4_EVENT_WRITE_CFL) {
        if (payload >= 3) {
            (void)s.next(base);
            uint32_t address = s.next(base);
            uint32_t value = s.next(base);
            gpu_store_phys_endian(base, address, value);
        }
    } else if (opcode == PM4_EVENT_WRITE_ZPD) {
        // Occlusion query event: nothing is actually drawn here, so leave the
        // query record to be filled with zero when D3D9 polls it.
        (void)GPU_RB_SAMPLE_COUNT_ADDR;
    } else if (opcode == PM4_WAIT_REG_MEM) {
        if (payload >= 5) {
            uint32_t info = s.next(base);
            uint32_t address = s.next(base);
            uint32_t reference = s.next(base);
            uint32_t mask = s.next(base);
            (void)s.next(base);
            gpu_wait_reg_mem(base, info, address, reference, mask);
        }
    } else if (opcode == PM4_SET_CONSTANT) {
        if (payload >= 1) {
            uint32_t offset_type = s.next(base);
            uint32_t index = offset_type & 0x7FFu;
            uint32_t kind = (offset_type >> 16) & 0xFFu;
            if (kind < 5) {
                for (uint32_t i = 1; i < payload; i++)
                    gpu_write_reg(base, kConstWindows[kind] + index + (i - 1), s.next(base));
            } else {
                s.skip(base, payload - 1);
            }
        }
    } else if (opcode == PM4_SET_CONSTANT2) {
        if (payload >= 1) {
            uint32_t index = s.next(base) & 0xFFFFu;
            for (uint32_t i = 1; i < payload; i++)
                gpu_write_reg(base, index + (i - 1), s.next(base));
        }
    } else if (opcode == PM4_LOAD_ALU_CONSTANT) {
        if (payload >= 3) {
            uint32_t address = s.next(base) & 0x3FFFFFFFu;
            uint32_t offset_type = s.next(base);
            uint32_t size = s.next(base) & 0xFFFu;
            uint32_t index = offset_type & 0x7FFu;
            uint32_t kind = (offset_type >> 16) & 0xFFu;
            if (kind < 5 && size) {
                uint32_t va = gpu_phys_to_guest(address);
                for (uint32_t i = 0; i < size; i++)
                    gpu_write_reg(base, kConstWindows[kind] + index + i, gr32(base, va + i * 4u));
            }
        }
    } else if (opcode == PM4_SET_BIN_MASK) {
        if (payload >= 2) {
            uint64_t high = s.next(base);
            uint64_t low = s.next(base);
            g_gpu.bin_mask = (high << 32) | low;
        }
    } else if (opcode == PM4_SET_BIN_SELECT) {
        if (payload >= 2) {
            uint64_t high = s.next(base);
            uint64_t low = s.next(base);
            g_gpu.bin_select = (high << 32) | low;
        }
    } else if (opcode == PM4_SET_BIN_MASK_LO || opcode == PM4_SET_BIN_MASK_HI ||
               opcode == PM4_SET_BIN_SELECT_LO || opcode == PM4_SET_BIN_SELECT_HI) {
        if (payload >= 1) {
            uint64_t value = s.next(base);
            uint64_t& target = (opcode == PM4_SET_BIN_MASK_LO || opcode == PM4_SET_BIN_MASK_HI)
                                 ? g_gpu.bin_mask : g_gpu.bin_select;
            if (opcode == PM4_SET_BIN_MASK_LO || opcode == PM4_SET_BIN_SELECT_LO)
                target = (target & 0xFFFFFFFF00000000ull) | value;
            else
                target = (target & 0xFFFFFFFFull) | (value << 32);
        }
    } else if (opcode == PM4_INTERRUPT) {
        if (payload >= 1) {
            uint32_t cpu_mask = s.next(base);
            if (t_gpu_dbg || g_gpu.batches.load() <= 8) {
                static std::atomic<int> intp{0};
                if (intp.fetch_add(1) < 60) {
                    std::fprintf(stderr, "[GPU] INTERRUPT_PKT batch=%u addr=%08x mask=%x depth=%d\n", g_gpu.batches.load(), s.addr_of(s.index - 2), cpu_mask, depth);
                    std::fflush(stderr);
                }
            }
            gpu_raise_cp_interrupt(base, ts, cpu_mask);
        }
    } else if (opcode == PM4_XE_SWAP) {
        if (payload >= 2) {
            (void)s.next(base); // signature
            (void)s.next(base); // front buffer physical
        }
        uint32_t swaps = g_gpu.swaps.fetch_add(1, std::memory_order_relaxed) + 1;
        if (swaps <= 4) {
            std::fprintf(stderr, "[GPU] XE_SWAP #%u lr-ring=%08x\n", swaps, s.addr_of(s.index - 1));
            std::fflush(stderr);
        }
    } else {
        // Draws, shader loads and state packets don't matter to the CPU/GPU
        // handshake; advance over whatever the handler did not consume.
    }

    const uint32_t used = before - s.remaining;
    if (used < payload) s.skip(base, payload - used);
}
static void gpu_execute_source(uint8_t* base, GpuThreadState& ts, GpuSource& s, int depth) {
    uint64_t work = 0;
    while (s.remaining) {
        if (++work > (8ull << 20)) {
            static std::atomic<int> n{0};
            if (n.fetch_add(1) < 4) { std::fprintf(stderr, "[GPU] ring batch work limit hit at %08x rem=%u depth=%d\n", s.addr_of(s.index), s.remaining, depth); std::fflush(stderr); }
            return;
        }
        uint32_t header = s.next(base);
        if (header == 0) continue;
        uint32_t type = header >> 30;
        t_gpu_cur_op = (type == 3) ? ((header >> 8) & 0x7Fu) : (type == 0 ? 0xFEu : (type == 1 ? 0xFDu : 0xFCu));
        uint32_t payload = (type == 1) ? 2u : (type == 2) ? 0u : (((header >> 16) & 0x3FFFu) + 1u);
        if (payload > s.remaining) {
            static std::atomic<int> n{0};
            if (n.fetch_add(1) < 8) {
                std::fprintf(stderr, "[GPU] truncated packet header=%08x type=%u payload=%u rem=%u at %08x depth=%d\n",
                    header, type, payload, s.remaining, s.addr_of(s.index - 1), depth);
                std::fflush(stderr);
            }
            return;
        }
        if (type == 3) {
            uint32_t opcode = (header >> 8) & 0x7Fu;
            if (!gpu_pm4_known(opcode)) {
                static std::atomic<int> un{0};
                if (un.fetch_add(1) < 16) {
                    std::fprintf(stderr, "[GPU] unknown type3 opcode %02x payload=%u header=%08x at %08x\n",
                        opcode, payload, header, s.addr_of(s.index - 1));
                    std::fflush(stderr);
                }
                s.skip(base, payload);
                continue;
            }
            if (header & 1u) {
                if (!(g_gpu.bin_select & g_gpu.bin_mask) || opcode == PM4_XE_SWAP) {
                    s.skip(base, payload);
                    continue;
                }
            }
            gpu_execute_type3(base, ts, s, header, payload, depth);
        } else if (type == 0) {
            uint32_t base_reg = header & 0x7FFFu;
            bool one = (header & 0x8000u) != 0;
            for (uint32_t i = 0; i < payload; i++)
                gpu_write_reg(base, one ? base_reg : base_reg + i, s.next(base));
        } else if (type == 1) {
            uint32_t first = header & 0x7FFu;
            uint32_t second = (header >> 11) & 0x7FFu;
            gpu_write_reg(base, first, s.next(base));
            if (payload >= 2) gpu_write_reg(base, second, s.next(base));
        } else {
            // type 2: no-op
        }
    }
}

static void gpu_vblank_thread(uint8_t* base) {
    GpuThreadState ts;
    gpu_thread_init(base, ts);
    auto period = std::chrono::nanoseconds(16666667);
    auto next = std::chrono::steady_clock::now() + period;
    while (true) {
        g_gpu.vblanks.fetch_add(1, std::memory_order_relaxed);
        gw32(base, GPU_DISPLAY_STATUS, 1);
        {
            uint32_t cb = g_gpu.callback.load(std::memory_order_acquire);
            uint32_t context = g_gpu.context.load(std::memory_order_acquire);
            if (cb) {
                std::lock_guard<std::mutex> lk(g_gpu.cb_mu);
                gpu_raise_cb(base, ts, 0, context, 0);
            }
        }
        auto now = std::chrono::steady_clock::now();
        if (now > next + period * 4) next = now + period;
        else next += period;
        if (next > now) {
            auto us = std::chrono::duration_cast<std::chrono::microseconds>(next - now).count();
            if (us > 0) hle_sleep_us((uint64_t)us);
        }
    }
}
static void gpu_time_thread(uint8_t* base) {
    while (true) {
        uint32_t val = (uint32_t)GetTickCount64();
        {
            std::lock_guard<std::mutex> lk(g_obj_mu);
            for (auto& th : g_ce_threads) {
                if (!th || !th->pcr) continue;
                uint32_t kth = gr32(base, th->pcr + 0x100);
                if (kth) gw32(base, kth + 0x58, val);
            }
        }
        if (g_ke_timestamp_addr) gw32(base, g_ke_timestamp_addr + 0x10, (uint32_t)GetTickCount64());
        hle_sleep_us(1000);
    }
}
static void gpu_ring_thread(uint8_t* base) {
    GpuThreadState ts;
    gpu_thread_init(base, ts);
    while (true) {
        uint32_t mask = g_gpu.ring_mask.load(std::memory_order_acquire);
        if (!mask) {
            hle_sleep_us(1000);
            continue;
        }
        uint32_t wptr = gr32(base, GPU_CP_RB_WPTR) & mask;
        uint32_t read = g_gpu.ring_read.load(std::memory_order_relaxed);
        if (wptr != read) {
            uint32_t avail = (wptr - read) & mask;
            if (avail) {
                uint32_t b = g_gpu.batches.fetch_add(1, std::memory_order_relaxed) + 1;
                if (b <= 8) {
                    std::fprintf(stderr, "[GPU] ring batch #%u read=%x wptr=%x avail=%u\n", b, read, wptr, avail);
                    if (b <= 4) {
                        uint32_t bv = g_gpu.ring_base_virt.load(std::memory_order_acquire);
                        std::fprintf(stderr, "[GPU]   words:");
                        for (uint32_t k = 0; k < avail && k < 80; k++)
                            std::fprintf(stderr, " %08x", gr32(base, bv + ((read + k) & mask) * 4u));
                        std::fprintf(stderr, "\n");
                    }
                    std::fflush(stderr);
                }
                t_gpu_dbg = 0;
                GpuSource s;
                s.base = g_gpu.ring_base_virt.load(std::memory_order_acquire);
                s.index = read;
                s.wrap_mask = mask;
                s.remaining = avail;
                gpu_execute_source(base, ts, s, 0);
            }
            g_gpu.ring_read.store(wptr, std::memory_order_relaxed);
            uint32_t wb = g_gpu.writeback_virt.load(std::memory_order_acquire);
            if (wb) gw32(base, wb, wptr);
            continue;
        }
        hle_sleep_us(100);
    }
}

void __imp__VdCallGraphicsNotificationRoutines(PPCContext& __restrict ctx, uint8_t* base) {
    (void)base; hle_note(__FUNCTION__);
    ctx.r3.u64 = 0;
}
void __imp__VdEnableDisableClockGating(PPCContext& __restrict ctx, uint8_t* base) { (void)base; hle_note(__FUNCTION__); ctx.r3.u64 = 0; }
void __imp__VdEnableRingBufferRPtrWriteBack(PPCContext& __restrict ctx, uint8_t* base) {
    (void)base; hle_note(__FUNCTION__);
    uint32_t va = gpu_phys_to_guest(ctx.r3.u32);
    g_gpu.writeback_virt.store(va, std::memory_order_release);
    if ((ctx.r3.u32 & 0x3Fu) == 0x3Cu) g_watch_sp_phys.store((ctx.r3.u32 & ~3u) - 0x3Cu, std::memory_order_relaxed);
    std::fprintf(stderr, "[GPU] read-ptr writeback physical=%08x -> va=%08x block_log2=%u\n",
        ctx.r3.u32, va, ctx.r4.u32);
    std::fflush(stderr);
    ctx.r3.u64 = 0;
}
void __imp__VdGetCurrentDisplayGamma(PPCContext& __restrict ctx, uint8_t* base) {
    hle_note(__FUNCTION__);
    if (ctx.r3.u32) gw32(base, ctx.r3.u32, 2);            // TV (BT.709)
    if (ctx.r4.u32) {
        float f = 2.22222233f;
        uint32_t bits = 0;
        std::memcpy(&bits, &f, 4);
        gw32(base, ctx.r4.u32, bits);
    }
    ctx.r3.u64 = 0;
}
void __imp__VdGetCurrentDisplayInformation(PPCContext& __restrict ctx, uint8_t* base) {
    hle_note(__FUNCTION__);
    uint32_t p = ctx.r3.u32;
    if (p) {
        for (int i = 0; i < 0x58; i += 4) gw32(base, p + i, 0);
        ce_w16(base, p + 0x00, 1280); ce_w16(base, p + 0x02, 720);
        gw32(base, p + 0x10, 1280); gw32(base, p + 0x14, 720);
        gw32(base, p + 0x18, 1280); gw32(base, p + 0x1C, 720);
        gw32(base, p + 0x20, 1); gw32(base, p + 0x30, 1);
        ce_w16(base, p + 0x40, 320); ce_w16(base, p + 0x42, 180);
        ce_w16(base, p + 0x44, 320); ce_w16(base, p + 0x46, 180);
        ce_w16(base, p + 0x48, 1280); ce_w16(base, p + 0x4A, 720);
        gw32(base, p + 0x4C, 0x42700000u);
        ce_w16(base, p + 0x56, 1280);
    }
    ctx.r3.u64 = 0;
}
void __imp__VdGetSystemCommandBuffer(PPCContext& __restrict ctx, uint8_t* base) {
    hle_note(__FUNCTION__);
    if (ctx.r3.u32) {
        for (int i = 0; i < 0x94; i += 4) gw32(base, ctx.r3.u32 + i, 0);
        gw32(base, ctx.r3.u32, 0xBEEF0000u);
    }
    if (ctx.r4.u32) gw32(base, ctx.r4.u32, 0xBEEF0001u);
    ctx.r3.u64 = 0;
}
void __imp__VdInitializeEngines(PPCContext& __restrict ctx, uint8_t* base) { (void)base; hle_note(__FUNCTION__); ctx.r3.u64 = 1; }
void __imp__VdInitializeRingBuffer(PPCContext& __restrict ctx, uint8_t* base) {
    (void)base; hle_note(__FUNCTION__);
    uint32_t log2 = ctx.r4.u32;
    if (log2 > 20) log2 = 20;
    uint32_t bytes = 8u << log2;
    uint32_t dwords = bytes / 4u;
    uint32_t mask = dwords ? (dwords - 1u) : 0;
    uint32_t va = gpu_phys_to_guest(ctx.r3.u32);
    g_gpu.ring_base_virt.store(va, std::memory_order_release);
    g_gpu.ring_read.store(0, std::memory_order_relaxed);
    g_gpu.ring_mask.store(mask, std::memory_order_release);
    std::fprintf(stderr, "[GPU] ring physical=%08x -> va=%08x log2=%u dwords=%u mask=%x\n",
        ctx.r3.u32, va, log2, dwords, mask);
    std::fflush(stderr);
    ctx.r3.u64 = 0;
}
void __imp__VdInitializeScalerCommandBuffer(PPCContext& __restrict ctx, uint8_t* base) { (void)base; hle_note(__FUNCTION__); ctx.r3.u64 = 0; }
void __imp__VdIsHSIOTrainingSucceeded(PPCContext& __restrict ctx, uint8_t* base) { (void)base; hle_note(__FUNCTION__); ctx.r3.u64 = 1; }
void __imp__VdPersistDisplay(PPCContext& __restrict ctx, uint8_t* base) { (void)base; hle_note(__FUNCTION__); ctx.r3.u64 = 1; }
void __imp__VdQueryVideoFlags(PPCContext& __restrict ctx, uint8_t* base) {
    (void)base; hle_note(__FUNCTION__);
    ctx.r3.u64 = 3; // widescreen | >=1280
}
void __imp__VdQueryVideoMode(PPCContext& __restrict ctx, uint8_t* base) {
    hle_note(__FUNCTION__);
    ce_video_mode(base, ctx.r3.u32);
    ctx.r3.u64 = 0;
}
void __imp__VdRetrainEDRAM(PPCContext& __restrict ctx, uint8_t* base) { (void)base; hle_note(__FUNCTION__); ctx.r3.u64 = 0; }
void __imp__VdRetrainEDRAMWorker(PPCContext& __restrict ctx, uint8_t* base) { (void)base; hle_note(__FUNCTION__); ctx.r3.u64 = 0; }
void __imp__VdSetDisplayMode(PPCContext& __restrict ctx, uint8_t* base) { (void)base; hle_note(__FUNCTION__); ctx.r3.u64 = 0; }
void __imp__VdSetDisplayModeOverride(PPCContext& __restrict ctx, uint8_t* base) { (void)base; hle_note(__FUNCTION__); ctx.r3.u64 = 0; }
void __imp__VdSetGraphicsInterruptCallback(PPCContext& __restrict ctx, uint8_t* base) {
    hle_note(__FUNCTION__);
    uint32_t cb = ctx.r3.u32, data = ctx.r4.u32;
    g_gpu.callback.store(cb, std::memory_order_release);
    g_gpu.context.store(data, std::memory_order_release);
    std::fprintf(stderr, "[GPU] callback=%08x context=%08x\n", cb, data);
    std::fflush(stderr);
    bool start = false;
    {
        std::lock_guard<std::mutex> lk(g_gpu.start_mu);
        if (cb && !g_gpu.started) { g_gpu.started = true; start = true; }
    }
    if (start) {
        uint8_t* b = base;
        std::thread([b]() { gpu_vblank_thread(b); }).detach();
        std::thread([b]() { gpu_ring_thread(b); }).detach();
        std::thread([b]() { gpu_time_thread(b); }).detach();
        std::fprintf(stderr, "[GPU] vblank and ring consumer threads started\n");
        std::fflush(stderr);
    }
    ctx.r3.u64 = 0;
}
void __imp__VdSetSystemCommandBufferGpuIdentifierAddress(PPCContext& __restrict ctx, uint8_t* base) {
    (void)base; hle_note(__FUNCTION__);
    std::fprintf(stderr, "[GPU] SetSystemCommandBufferGpuIdentifierAddress addr=%08x tid=%u\n", ctx.r3.u32, ce_cur_tid());
    std::fflush(stderr);
    ctx.r3.u64 = 0;
}
void __imp__VdShutdownEngines(PPCContext& __restrict ctx, uint8_t* base) { (void)base; hle_note(__FUNCTION__); ctx.r3.u64 = 0; }
void __imp__VdSwap(PPCContext& __restrict ctx, uint8_t* base) {
    hle_note(__FUNCTION__);
    const uint32_t kReservedDwords = 64;
    const uint32_t kSwapSignature = 0x53574150u; // 'SWAP'
    const uint32_t kXeSwapPacket = 0xC0000000u | (3u << 16) | (0x64u << 8);
    const uint32_t kType2Nop = 0x80000000u;
    uint32_t dst = ctx.r3.u32;
    if (dst) {
        uint32_t fetch = ctx.r4.u32;
        uint32_t front_buffer = 0;
        if (ctx.r8.u32) front_buffer = gr32(base, ctx.r8.u32);
        uint32_t size = fetch ? gr32(base, fetch + 8) : 0;
        uint32_t width = fetch ? ((size & 0x1FFFu) + 1u) : 1280u;
        uint32_t height = fetch ? (((size >> 13) & 0x1FFFu) + 1u) : 720u;
        uint32_t front_phys = front_buffer ? gpu_va_to_phys(front_buffer) : 0;
        uint32_t dwords[64];
        uint32_t i = 0;
        dwords[i++] = kXeSwapPacket;
        dwords[i++] = kSwapSignature;
        dwords[i++] = front_phys;
        dwords[i++] = width;
        dwords[i++] = height;
        while (i < kReservedDwords) dwords[i++] = kType2Nop;
        for (i = 0; i < kReservedDwords; i++) gw32(base, dst + i * 4u, dwords[i]);
    }
    static std::atomic<uint32_t> calls{0};
    uint32_t n = calls.fetch_add(1, std::memory_order_relaxed) + 1;
    if (n <= 4) {
        uint32_t f[6] = {};
        if (ctx.r4.u32) for (int k = 0; k < 6; k++) f[k] = gr32(base, ctx.r4.u32 + k * 4u);
        uint32_t fb = ctx.r8.u32 ? gr32(base, ctx.r8.u32) : 0;
        uint32_t r9v = ctx.r9.u32 ? gr32(base, ctx.r9.u32) : 0;
        uint32_t r10v = ctx.r10.u32 ? gr32(base, ctx.r10.u32) : 0;
        uint32_t sp0 = ctx.r1.u32 + 0x54u, sp1 = ctx.r1.u32 + 0x5Cu;
        uint32_t wptr = gr32(base, sp0), hptr = gr32(base, sp1);
        uint32_t wv = wptr ? gr32(base, wptr) : 0, hv = hptr ? gr32(base, hptr) : 0;
        std::fprintf(stderr, "[GPU] VdSwap #%u tid=%u dst=%08x fetchptr=%08x fetch=%08x,%08x,%08x,%08x,%08x,%08x frontptr=%08x fb=%08x r9=%08x/%08x r10=%08x/%08x wptr=%08x/%08x hptr=%08x/%08x r1=%08x\n",
            n, ce_cur_tid(), dst, ctx.r4.u32, f[0], f[1], f[2], f[3], f[4], f[5],
            ctx.r8.u32, fb, ctx.r9.u32, r9v, ctx.r10.u32, r10v,
            wptr, wv, hptr, hv, ctx.r1.u32);
        std::fflush(stderr);
    }
    ctx.r3.u64 = 0;
}
void __imp__XAudioGetSpeakerConfig(PPCContext& __restrict ctx, uint8_t* base) {
    hle_note(__FUNCTION__);
    std::fprintf(stderr, "[XAUDIO] GetSpeakerConfig tid=%u lr=%08x out=%08x\n", ce_cur_tid(), (unsigned)ctx.lr, ctx.r3.u32);
    std::fflush(stderr);
    if (ctx.r3.u32) gw32(base, ctx.r3.u32, 0x00010001u);
    ctx.r3.u64 = 0;
}
void __imp__XAudioGetVoiceCategoryVolume(PPCContext& __restrict ctx, uint8_t* base) {
    hle_note(__FUNCTION__);
    std::fprintf(stderr, "[XAUDIO] GetVoiceCategoryVolume tid=%u lr=%08x cat=%u out=%08x\n", ce_cur_tid(), (unsigned)ctx.lr, ctx.r3.u32, ctx.r4.u32);
    std::fflush(stderr);
    if (ctx.r4.u32) gw32(base, ctx.r4.u32, 0x3f800000u);
    ctx.r3.u64 = 0;
}
struct XAudioWorkerState {
    ThreadLocalState tls{};
    uint32_t pcr = 0, kth = 0, stack = 0;
    int slot = -1;
    uint32_t callback = 0, context = 0;
    static constexpr uint32_t kStackSize = 0x40000u;
};
struct XaClientSlot {
    uint32_t callback = 0, context = 0;
    bool active = false;
};
static std::mutex g_xa_mu;
static XaClientSlot g_xa_clients[8];
static std::atomic<uint32_t> g_xa_calls{0};


static void xaudio_bt(const char* tag, uint8_t* base, uint32_t sp) {
    std::fprintf(stderr, "[XAUDIO] BT %s sp=%08x:", tag, sp);
    for (int d = 0; d < 10 && sp >= 0x80000000u; d++) {
        uint32_t next = gr32(base, sp);
        uint32_t lr = gr32(base, next - 8u);
        std::fprintf(stderr, " [%d]sp=%08x lr=%08x", d, sp, lr);
        if (next <= sp || next > 0xC0000000u) break;
        sp = next;
    }
    std::fprintf(stderr, "\n");
    std::fflush(stderr);
}
static void xaudio_worker_thread(uint8_t* base, int slot) {
    auto* ts = new XAudioWorkerState();
    ts->slot = slot;
    uint32_t pcr = heap_alloc(0x400);
    uint32_t tlsb = heap_alloc(0x1000);
    uint32_t kth = heap_alloc(0x400);
    uint32_t stk = heap_alloc(XAudioWorkerState::kStackSize);
    gw32(base, pcr + 0x00, tlsb);
    gw32(base, pcr + 0x30, pcr);
    gw32(base, pcr + 0x70, stk + XAudioWorkerState::kStackSize);
    gw32(base, pcr + 0x100, kth);
    base[pcr + 0x10C] = 0;
    ts->pcr = pcr; ts->kth = kth; ts->stack = stk;
    uint32_t tid = g_ce_next_tid.fetch_add(1);
    gw32(base, kth + 0x14C, tid);
    ts->tls.tid = tid;
    ts->tls.base = base;
    ts->tls.pcr = pcr;
    ts->tls.guest_obj = kth;
    ts->tls.is_main = false;
    tls_cur = &ts->tls;
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
    while (true) {
        uint32_t callback = 0, context = 0;
        {
            std::lock_guard<std::mutex> lk(g_xa_mu);
            if (slot < 0 || slot >= 8 || !g_xa_clients[slot].active) {
                std::fprintf(stderr, "[XAUDIO] worker slot=%d exit (unregistered) tid=%u\n", slot, tid);
                std::fflush(stderr);
                break;
            }
            callback = g_xa_clients[slot].callback;
            context = g_xa_clients[slot].context;
        }
        uint32_t callno = g_xa_calls.fetch_add(1) + 1;
        if (callno <= 8) {
            std::fprintf(stderr, "[XAUDIO] cb#%u slot=%d tid=%u cb=%08x ctx=%08x [ctx]=%08x\n",
                callno, slot, tid, callback, context, context ? gr32(base, context) : 0);
            std::fflush(stderr);
        }
        PPCFunc* fn = PPC_LOOKUP_FUNC(base, callback);
        if (fn) {
            PPCContext ctx{};
            ctx.r1.u64 = ((uint64_t)stk + XAudioWorkerState::kStackSize - 0x100u) & ~0xFULL;
            ctx.r13.u64 = pcr;
            ctx.lr = 0;
            ctx.r3.u64 = context;
            ctx.r4.u64 = 0;
            ctx.r5.u64 = 0;
            ts->tls.ctx = &ctx;
            fn(ctx, base);
            ts->tls.ctx = nullptr;
            if (callno <= 8) {
                uint32_t cr3 = (uint32_t)ctx.r3.u64, clr = (uint32_t)ctx.lr;
                std::fprintf(stderr, "[XAUDIO] cb#%u done r3=%08x lr=%08x [ctx]=%08x\n",
                    callno, cr3, clr, context ? gr32(base, context) : 0);
                std::fflush(stderr);
            }
        }
        std::this_thread::sleep_for(std::chrono::microseconds(5333));
    }
}
void __imp__XAudioRegisterRenderDriverClient(PPCContext& __restrict ctx, uint8_t* base) {
    hle_note(__FUNCTION__);
    uint32_t desc = ctx.r3.u32;
    uint32_t out_handle = ctx.r4.u32;
    uint32_t callback = desc ? gr32(base, desc + 0) : 0;
    uint32_t context = desc ? gr32(base, desc + 4) : 0;
    int slot = -1;
    {
        std::lock_guard<std::mutex> lk(g_xa_mu);
        for (int i = 0; i < 8; i++) if (!g_xa_clients[i].active) { slot = i; break; }
        if (slot >= 0) {
            g_xa_clients[slot].callback = callback;
            g_xa_clients[slot].context = context;
            g_xa_clients[slot].active = true;
        }
    }
    uint32_t handle = slot >= 0 ? (0x41550000u | (uint32_t)slot) : 0;
    {
        uint32_t saved_lr = gr32(base, ctx.r1.u32 + 0x78u);
        std::fprintf(stderr, "[XAUDIO] Register tid=%u lr=%08x savedlr=%08x r1=%08x desc=%08x cb=%08x ctx=%08x out=%08x slot=%d handle=%08x [ctx]=%08x\n",
            ce_cur_tid(), (unsigned)ctx.lr, saved_lr, ctx.r1.u32, desc, callback, context, out_handle, slot, handle, context ? gr32(base, context) : 0);
        std::fprintf(stderr, "[XAUDIO]   stack:");
        for (int i = -2; i < 34; i++) std::fprintf(stderr, " %08x", gr32(base, ctx.r1.u32 + i * 4));
        std::fprintf(stderr, "\n");
    }
    std::fflush(stderr);
    xaudio_bt("reg", base, ctx.r1.u32);
    if (out_handle) gw32(base, out_handle, handle);
    if (slot >= 0 && callback) {
        std::thread(xaudio_worker_thread, base, slot).detach();
    }
    ctx.r3.u64 = 0;
}
void __imp__XAudioSubmitRenderDriverFrame(PPCContext& __restrict ctx, uint8_t* base) {
    (void)base; hle_note(__FUNCTION__);
    { static std::atomic<int> n{0}; if (n.fetch_add(1) < 8) {
        std::fprintf(stderr, "[XAUDIO] Submit tid=%u handle=%08x frame=%08x\n", ce_cur_tid(), ctx.r3.u32, ctx.r4.u32);
        std::fflush(stderr);
    } }
    ctx.r3.u64 = 0;
}
void __imp__XAudioUnregisterRenderDriverClient(PPCContext& __restrict ctx, uint8_t* base) {
    (void)base; hle_note(__FUNCTION__);
    uint32_t handle = ctx.r3.u32;
    int slot = (int)(handle & 0xFF);
    {
        uint32_t saved_lr = gr32(base, ctx.r1.u32 + 0x68u);
        std::fprintf(stderr, "[XAUDIO] Unregister tid=%u lr=%08x savedlr=%08x r1=%08x handle=%08x slot=%d\n",
            ce_cur_tid(), (unsigned)ctx.lr, saved_lr, ctx.r1.u32, handle, slot);
        std::fprintf(stderr, "[XAUDIO]   stack:");
        for (int i = -2; i < 34; i++) std::fprintf(stderr, " %08x", gr32(base, ctx.r1.u32 + i * 4));
        std::fprintf(stderr, "\n");
    }
    std::fflush(stderr);
    xaudio_bt("unreg", base, ctx.r1.u32);
    if (slot >= 0 && slot < 8) {
        std::lock_guard<std::mutex> lk(g_xa_mu);
        g_xa_clients[slot].active = false;
    }
    ctx.r3.u64 = 0;
}
void __imp__XGetAVPack(PPCContext& __restrict ctx, uint8_t* base) { (void)base; hle_note(__FUNCTION__); ctx.r3.u64 = 0; }
void __imp__XGetGameRegion(PPCContext& __restrict ctx, uint8_t* base) { (void)base; hle_note(__FUNCTION__); ctx.r3.u64 = 0; }
void __imp__XGetVideoMode(PPCContext& __restrict ctx, uint8_t* base) {
    hle_note(__FUNCTION__);
    uint32_t p = ctx.r3.u32;
    if (p) {
        for (int i = 0; i < 12; i++) gw32(base, p + i * 4, 0);
        gw32(base, p + 0x00, 1280);        // display_width
        gw32(base, p + 0x04, 720);         // display_height
        gw32(base, p + 0x08, 0);           // is_interlaced
        gw32(base, p + 0x0C, 1);           // is_widescreen
        gw32(base, p + 0x10, 1);           // is_hi_def
        gw32(base, p + 0x14, 0x42700000u); // refresh_rate = 60.0f
        gw32(base, p + 0x18, 1);           // video_standard = NTSC
        gw32(base, p + 0x1C, 0x4A);
    }
    ctx.r3.u64 = 1; // BOOL true
}
void __imp__XMACreateContext(PPCContext& __restrict ctx, uint8_t* base) { (void)base; hle_note(__FUNCTION__); ctx.r3.u64 = 0; }
void __imp__XMAReleaseContext(PPCContext& __restrict ctx, uint8_t* base) { (void)base; hle_note(__FUNCTION__); ctx.r3.u64 = 0; }
void __imp__XMsgCancelIORequest(PPCContext& __restrict ctx, uint8_t* base) { (void)base; hle_note(__FUNCTION__); ctx.r3.u64 = 0; }
void __imp__XMsgCompleteIORequest(PPCContext& __restrict ctx, uint8_t* base) { (void)base; hle_note(__FUNCTION__); ctx.r3.u64 = 0; }
void __imp__XMsgInProcessCall(PPCContext& __restrict ctx, uint8_t* base) { (void)base; hle_note(__FUNCTION__); ctx.r3.u64 = 0; }
void __imp__XMsgStartIORequest(PPCContext& __restrict ctx, uint8_t* base) { (void)base; hle_note(__FUNCTION__); ctx.r3.u64 = 0; }
void __imp__XMsgStartIORequestEx(PPCContext& __restrict ctx, uint8_t* base) { (void)base; hle_note(__FUNCTION__); ctx.r3.u64 = 0; }
void __imp__XNetLogonGetMachineID(PPCContext& __restrict ctx, uint8_t* base) { (void)base; hle_note(__FUNCTION__); ctx.r3.u64 = 0; }
void __imp__XNetLogonGetTitleID(PPCContext& __restrict ctx, uint8_t* base) { (void)base; hle_note(__FUNCTION__); ctx.r3.u64 = 0; }
void __imp__XNotifyGetNext(PPCContext& __restrict ctx, uint8_t* base) { (void)base; hle_note(__FUNCTION__); ctx.r3.u64 = 0; }
void __imp__XNotifyPositionUI(PPCContext& __restrict ctx, uint8_t* base) { (void)base; hle_note(__FUNCTION__); ctx.r3.u64 = 0; }
// signature not yet confirmed -- log the arguments for the next triage run
void __imp__XamAlloc(PPCContext& __restrict ctx, uint8_t* base) {
    (void)base; hle_note(__FUNCTION__);
    std::fprintf(stderr, "[HLE-ARGS] XamAlloc r3=0x%llx r4=0x%llx r5=0x%llx\n",
        (unsigned long long)ctx.r3.u64, (unsigned long long)ctx.r4.u64, (unsigned long long)ctx.r5.u64);
    ctx.r3.u64 = 0;
}
void __imp__XamBackgroundDownloadItemGetHistoryStatus(PPCContext& __restrict ctx, uint8_t* base) { (void)base; hle_note(__FUNCTION__); ctx.r3.u64 = 0; }
void __imp__XamBackgroundDownloadItemGetStatus(PPCContext& __restrict ctx, uint8_t* base) { (void)base; hle_note(__FUNCTION__); ctx.r3.u64 = 0; }
void __imp__XamBackgroundDownloadSetMode(PPCContext& __restrict ctx, uint8_t* base) { (void)base; hle_note(__FUNCTION__); ctx.r3.u64 = 0; }
struct HleContentEnum { uint32_t handle; int kind; bool done; };
static std::mutex g_content_enum_mu;
static std::vector<HleContentEnum> g_content_enums;
static std::atomic<uint32_t> g_content_enum_next{0xE1000000u};
static uint32_t content_enum_new(int kind) {
    std::lock_guard<std::mutex> lk(g_content_enum_mu);
    HleContentEnum e{ g_content_enum_next.fetch_add(1), kind, false };
    g_content_enums.push_back(e);
    return e.handle;
}
void __imp__XamContentClose(PPCContext& __restrict ctx, uint8_t* base) {
    hle_note(__FUNCTION__);
    std::string root = ce_read_cstr(base, ctx.r3.u32, 64);
    std::string key = ce_lower(root);
    if (!key.empty() && key.back() != ':') key += ':';
    {
        std::lock_guard<std::mutex> lk(g_stfs_mu);
        g_stfs_mounts.erase(key);
    }
    {
        std::lock_guard<std::mutex> lk(g_content_mu);
        g_content_dirs.erase(key);
    }
    { static std::atomic<int> n{0}; if (n.fetch_add(1) < 20) {
        std::fprintf(stderr, "[XCONTENT] Close root='%s' ov=%08x\n", root.c_str(), ctx.r4.u32);
        std::fflush(stderr);
    } }
    uint32_t overlapped = ctx.r4.u32;
    ctx.r3.u64 = overlapped ? 997u : 0u;
}
void __imp__XamContentCreateDeviceEnumerator(PPCContext& __restrict ctx, uint8_t* base) {
    hle_note(__FUNCTION__);
    uint32_t max_count = ctx.r5.u32;
    uint32_t buffer_size_ptr = ctx.r6.u32;
    uint32_t handle_out = ctx.r7.u32;
    if (!handle_out) { ctx.r3.u64 = 0x80070057ull; return; }
    if (buffer_size_ptr) gw32(base, buffer_size_ptr, max_count * 0x50u);
    gw32(base, handle_out, content_enum_new(0));
    ctx.r3.u64 = 0;
}
void __imp__XamContentCreateEnumerator(PPCContext& __restrict ctx, uint8_t* base) {
    hle_note(__FUNCTION__);
    uint32_t items_per = ctx.r7.u32;
    uint32_t buffer_size_ptr = ctx.r8.u32;
    uint32_t handle_out = ctx.r9.u32;
    if (!handle_out) { ctx.r3.u64 = 0x80070057ull; return; }
    if (buffer_size_ptr) gw32(base, buffer_size_ptr, items_per * 0x134u);
    gw32(base, handle_out, content_enum_new(1));
    ctx.r3.u64 = 0;
}
void __imp__XamContentCreateEx(PPCContext& __restrict ctx, uint8_t* base) {
    hle_note(__FUNCTION__);
    uint32_t rootp = ctx.r4.u32;
    uint32_t cd = ctx.r5.u32;
    uint32_t flags = ctx.r6.u32;
    uint32_t disp_ptr = ctx.r7.u32;
    uint32_t lic_ptr = ctx.r8.u32;
    uint32_t cache_size = ctx.r9.u32;
    uint64_t content_size = ctx.r10.u64;
    uint32_t overlapped = gr32(base, ctx.r1.u32 + 0x54);
    std::string root = ce_read_cstr(base, rootp, 128);
    uint32_t device_id = 0, ctype = 0;
    std::string fname;
    if (cd) {
        device_id = gr32(base, cd + 0);
        ctype = gr32(base, cd + 4);
        fname = ce_read_cstr(base, cd + 0x108, 42);
        if (fname.empty()) {
            // Fallback for older path: find the title-id prefix in the content struct.
            for (uint32_t k = 0; k + 8 <= 0x134u; k++) {
                if (memcmp(base + cd + k, "4B4E085E", 8) == 0) {
                    std::string s;
                    for (uint32_t q = k; q < 0x134u; q++) {
                        unsigned char c = base[cd + q];
                        if (!(c >= 32 && c < 127)) break;
                        s.push_back((char)c);
                    }
                    fname = s;
                    break;
                }
            }
        }
    }
    std::string key = ce_lower(root);
    if (!key.empty() && key.back() != ':') key += ':';
    std::string g_root = ce_game_root();
    size_t sp = g_root.find_last_of("\\/");
    std::string parent = (sp == std::string::npos) ? g_root : g_root.substr(0, sp);
    std::string title_dir = "4B4E085E";
    char type_buf[16];
    std::snprintf(type_buf, sizeof(type_buf), "%08X", ctype);
    std::string safe_name = fname.empty() ? std::string("save") : fname;
    for (char& c : safe_name) {
        if (c == '\\' || c == '/' || c == ':') c = '_';
    }
    std::string pkg = parent + "\\" + title_dir + "\\" + type_buf + "\\" + safe_name;

    bool exists = GetFileAttributesA(pkg.c_str()) != INVALID_FILE_ATTRIBUTES;
    uint32_t disposition_nib = flags & 0xFu;
    uint32_t disp = 0; // 1=created, 2=opened
    uint32_t result = 0;
    bool is_stfs_content = (ctype != 1) && (key != "save:");
    if (disposition_nib == 3) { // OPEN_EXISTING
        if (!exists) result = 3; // ERROR_PATH_NOT_FOUND
        else disp = 2;
    } else if (disposition_nib == 1) { // CREATE_NEW
        if (exists) result = 183; // ERROR_ALREADY_EXISTS
        else disp = 1;
    } else if (disposition_nib == 2) { // CREATE_ALWAYS
        if (exists) ce_remove_tree(pkg);
        disp = 1;
    } else if (disposition_nib == 4) { // OPEN_ALWAYS
        disp = exists ? 2 : 1;
    } else if (disposition_nib == 5) { // TRUNCATE_EXISTING
        if (!exists) result = 3;
        else { ce_remove_tree(pkg); disp = 1; }
    } else {
        result = 87; // ERROR_INVALID_PARAMETER
    }

    if (result == 0) {
        if (disp == 1) {
            if (!ce_mkdirs(pkg)) result = 5; // ACCESS_DENIED
        }
        if (result == 0) {
            std::lock_guard<std::mutex> lk_stfs(g_stfs_mu);
            g_stfs_mounts.erase(key);
            if (is_stfs_content) {
                auto m = ce_stfs_load(key, pkg);
                if (m) {
                    g_stfs_mounts[key] = m;
                } else {
                    // Fall back to a plain directory mount if it is a directory.
                    DWORD a = GetFileAttributesA(pkg.c_str());
                    if (a == INVALID_FILE_ATTRIBUTES) {
                        result = 3;
                    } else if (a & FILE_ATTRIBUTE_DIRECTORY) {
                        std::lock_guard<std::mutex> lk_c(g_content_mu);
                        g_content_dirs[key] = pkg;
                    } else {
                        result = 2; // FILE_NOT_FOUND
                    }
                }
            }
            if (result == 0 && !is_stfs_content) {
                std::lock_guard<std::mutex> lk_c(g_content_mu);
                g_content_dirs[key] = pkg;
            }
        }
    }
    if (disp_ptr && result == 0) gw32(base, disp_ptr, disp);
    if (lic_ptr && result == 0) gw32(base, lic_ptr, 0);
    { static std::atomic<int> n{0}; int cur = n.fetch_add(1);
      if (cur < 30) {
        std::fprintf(stderr, "[XCONTENT] CreateEx user=%u root='%s' flags=%x disp=%u dev=%u ctype=%u fname='%s' pkg='%s' -> res=%u r7=%08x r8=%08x r9=%x r10=%llx ov=%08x\n",
            ctx.r3.u32, root.c_str(), flags, disp, device_id, ctype, fname.c_str(), pkg.c_str(),
            result, disp_ptr, lic_ptr, cache_size, (unsigned long long)content_size, overlapped);
        std::fflush(stderr);
      } }
    ctx.r3.u64 = result;
}
void __imp__XamContentDelete(PPCContext& __restrict ctx, uint8_t* base) { (void)base; hle_note(__FUNCTION__); ctx.r3.u64 = 0; }
void __imp__XamContentFlush(PPCContext& __restrict ctx, uint8_t* base) { (void)base; hle_note(__FUNCTION__); ctx.r3.u64 = 0; }
void __imp__XamContentGetDeviceData(PPCContext& __restrict ctx, uint8_t* base) {
    hle_note(__FUNCTION__);
    uint32_t device_id = ctx.r3.u32;
    uint32_t out = ctx.r4.u32;
    { static std::atomic<int> n{0}; if (n.fetch_add(1) < 10) {
        std::fprintf(stderr, "[XCONTENT] GetDeviceData dev=%u out=%08x\n", device_id, out);
        std::fflush(stderr);
    } }
    if (device_id != 1 && device_id != 2) { ctx.r3.u64 = 1167u; return; }
    if (!out) { ctx.r3.u64 = 87u; return; }
    for (uint32_t k = 0; k < 0x50; k += 4) gw32(base, out + k, 0);
    if (device_id == 1) {
        gw32(base, out + 0, 1);                // device_id = HDD
        gw32(base, out + 4, 1);                // device_type = HDD
        gw64(base, out + 8, 20ull << 30);      // total_bytes (20 GB)
        gw64(base, out + 16, 10ull << 30);     // free_bytes (10 GB)
        const char* nm = "Dummy HDD";
        for (uint32_t k = 0; nm[k] && k < 27; k++) gw16(base, out + 24 + k * 2, (uint16_t)(uint8_t)nm[k]);
    } else {
        gw32(base, out + 0, 2);                // device_id = ODD
        gw32(base, out + 4, 4);                // device_type = ODD
        gw64(base, out + 8, 7ull << 30);       // total_bytes (7 GB)
        gw64(base, out + 16, 0);
        const char* nm = "Dummy ODD";
        for (uint32_t k = 0; nm[k] && k < 27; k++) gw16(base, out + 24 + k * 2, (uint16_t)(uint8_t)nm[k]);
    }
    ctx.r3.u64 = 0;
}
void __imp__XamContentGetDeviceState(PPCContext& __restrict ctx, uint8_t* base) {
    (void)base;
    hle_note(__FUNCTION__);
    uint32_t device_id = ctx.r3.u32;
    uint32_t overlapped = ctx.r4.u32;
    { static std::atomic<int> n{0}; if (n.fetch_add(1) < 10) {
        std::fprintf(stderr, "[XCONTENT] GetDeviceState dev=%u ov=%08x\n", device_id, overlapped);
        std::fflush(stderr);
    } }
    if (device_id != 1 && device_id != 2) { ctx.r3.u64 = 1167u; return; }
    ctx.r3.u64 = 0;
}
void __imp__XamContentGetLicenseMask(PPCContext& __restrict ctx, uint8_t* base) {
    hle_note(__FUNCTION__);
    uint32_t mask_ptr = ctx.r3.u32;
    if (!mask_ptr) { ctx.r3.u64 = 87; return; }
    gw32(base, mask_ptr, 0); // no licenses enabled
    ctx.r3.u64 = 0;
}
void __imp__XamContentResolve(PPCContext& __restrict ctx, uint8_t* base) { (void)base; hle_note(__FUNCTION__); ctx.r3.u64 = 0; }
void __imp__XamCreateEnumeratorHandle(PPCContext& __restrict ctx, uint8_t* base) { (void)base; hle_note(__FUNCTION__); ctx.r3.u64 = 0; }
void __imp__XamEnableInactivityProcessing(PPCContext& __restrict ctx, uint8_t* base) { (void)base; hle_note(__FUNCTION__); ctx.r3.u64 = 0; }
void __imp__XamEnumerate(PPCContext& __restrict ctx, uint8_t* base) {
    hle_note(__FUNCTION__);
    uint32_t handle = ctx.r3.u32;
    uint32_t buf = ctx.r5.u32;      // r4 = flags (wrapper shifts args)
    uint32_t bufsize = ctx.r6.u32;
    uint32_t count_ptr = ctx.r7.u32;
    int kind = -1; bool done = true;
    {
        std::lock_guard<std::mutex> lk(g_content_enum_mu);
        for (auto& e : g_content_enums) {
            if (e.handle == handle) { kind = e.kind; done = e.done; e.done = true; break; }
        }
    }
    if (kind < 0) {
        if (count_ptr) gw32(base, count_ptr, 0);
        ctx.r3.u64 = 18; // ERROR_NO_MORE_FILES
        return;
    }
    if (done) {
        if (count_ptr) gw32(base, count_ptr, 0);
        ctx.r3.u64 = 18;
        return;
    }
    if (kind == 0 && buf && bufsize >= 0x50) {
        for (uint32_t off = 0; off < 0x50; off += 4) gw32(base, buf + off, 0);
        gw32(base, buf + 0, 1);                // device_id = HDD
        gw32(base, buf + 4, 1);                // device_type = HDD
        gw64(base, buf + 8, 0x500000000ull);   // total_bytes (20 GB)
        gw64(base, buf + 16, 0x280000000ull);  // free_bytes (10 GB)
        const char* nm = "Dummy HDD";
        for (uint32_t i = 0; nm[i] && i < 27; i++) gw16(base, buf + 24 + i * 2, (uint16_t)(uint8_t)nm[i]);
        if (count_ptr) gw32(base, count_ptr, 1);
    } else {
        if (count_ptr) gw32(base, count_ptr, 0);
    }
    ctx.r3.u64 = 0;
}
void __imp__XamFree(PPCContext& __restrict ctx, uint8_t* base) { (void)base; hle_note(__FUNCTION__); ctx.r3.u64 = 0; }
void __imp__XamFreeToken(PPCContext& __restrict ctx, uint8_t* base) { (void)base; hle_note(__FUNCTION__); ctx.r3.u64 = 0; }
void __imp__XamGetCurrentTitleId(PPCContext& __restrict ctx, uint8_t* base) { (void)base; hle_note(__FUNCTION__); ctx.r3.u64 = 0; }
void __imp__XamGetExecutionId(PPCContext& __restrict ctx, uint8_t* base) { (void)base; hle_note(__FUNCTION__); ctx.r3.u64 = 0; }
void __imp__XamGetLanguage(PPCContext& __restrict ctx, uint8_t* base) { (void)base; hle_note(__FUNCTION__); ctx.r3.u64 = 0; }
void __imp__XamGetLocaleEx(PPCContext& __restrict ctx, uint8_t* base) { (void)base; hle_note(__FUNCTION__); ctx.r3.u64 = 0; }
void __imp__XamGetOverlappedResult(PPCContext& __restrict ctx, uint8_t* base) { (void)base; hle_note(__FUNCTION__); ctx.r3.u64 = 0; }
void __imp__XamGetPrivateEnumStructureFromHandle(PPCContext& __restrict ctx, uint8_t* base) { (void)base; hle_note(__FUNCTION__); ctx.r3.u64 = 0; }
void __imp__XamGetSystemVersion(PPCContext& __restrict ctx, uint8_t* base) { (void)base; hle_note(__FUNCTION__); ctx.r3.u64 = 0; }
void __imp__XamGetToken(PPCContext& __restrict ctx, uint8_t* base) { (void)base; hle_note(__FUNCTION__); ctx.r3.u64 = 0; }
void __imp__XamInputGetCapabilities(PPCContext& __restrict ctx, uint8_t* base) { (void)base; hle_note(__FUNCTION__); ctx.r3.u64 = 0; }
void __imp__XamInputGetKeystrokeEx(PPCContext& __restrict ctx, uint8_t* base) {
    hle_note(__FUNCTION__);
    uint32_t flags = ctx.r4.u32;
    uint32_t ks_ptr = ctx.r5.u32;
    if (!ks_ptr) { ctx.r3.u64 = 0xA0ull; return; } // ERROR_BAD_ARGUMENTS
    if ((flags & 0xFF) && (flags & 1) == 0) { ctx.r3.u64 = 0x48Full; return; }
    for (int i = 0; i < 4; i++) gw32(base, ks_ptr + i * 4, 0);
    ctx.r3.u64 = 0x10D2ull; // ERROR_EMPTY: no pending keystroke
}
void __imp__XamInputGetState(PPCContext& __restrict ctx, uint8_t* base) {
    hle_note(__FUNCTION__);
    { static std::atomic<int> n{0}; if (n.fetch_add(1) < 8) { std::fprintf(stderr, "[DBG InputState] lr=%08x r3=%x r4=%x r5=%08x\n", (unsigned)ctx.lr, ctx.r3.u32, ctx.r4.u32, ctx.r5.u32); std::fflush(stderr); } }
    { static std::atomic<unsigned long long> last{0}; unsigned long long now = GetTickCount64();
      if (now - last.load() > 1500 && last.exchange(now) + 1500 < now) {
          uint32_t slot = gr32(base, 0x82000954); uint32_t canvas = slot ? gr32(base, slot) : 0;
          if (canvas) {
              if (false && g_gpu.callback.load() && (base[canvas + 11070] & 2) == 0) {
                  base[canvas + 11070] |= 2;
                  std::fprintf(stderr, "[FORCEFLAG] set render-enable bit2 on canvas %08x (was %02x)\n", canvas, base[canvas + 11070] ^ 2);
                  std::fflush(stderr);
              }
              std::fprintf(stderr, "[CANVAS %llu] c=%08x f70=%02x f71=%02x f68=%02x f69=%02x f72=%02x 24584=%x 24596=%x 21940=%x 21936=%x 21952=%x 21956=%x 21960=%x 14088=%x 14092=%x 11024=%x 11028=%x\n",
                  now, canvas, base[canvas+11070], base[canvas+11071], base[canvas+11068], base[canvas+11069], base[canvas+11072],
                  gr32(base,canvas+24584), gr32(base,canvas+24596), gr32(base,canvas+21940), gr32(base,canvas+21936),
                  gr32(base,canvas+21952), gr32(base,canvas+21956), gr32(base,canvas+21960),
                  gr32(base,canvas+14088), gr32(base,canvas+14092), gr32(base,canvas+11024), gr32(base,canvas+11028));
              uint32_t s1 = gr32(base, 0x82000954), s2 = gr32(base, 0x82000958);
              std::fprintf(stderr, "[GLOBALS] s1=%08x u1=%08x s2=%08x u2=%08x ptype=%u cover=%d mapbd3e=%08x\n",
                  s1, s1 ? gr32(base, s1) : 0, s2, s2 ? gr32(base, s2) : 0, g_process_type.load(std::memory_order_relaxed),
                  (int)gpu_heap_covers(0x4000bd3eu), gpu_phys_to_guest(0x0000bd3eu));
              std::fflush(stderr);
              std::fprintf(stderr, "[GPUSTAT] swaps=%u batches=%u ints=%u wptr=%x read=%x wb=%x vbl=%u\n",
                  g_gpu.swaps.load(), g_gpu.batches.load(), g_gpu.interrupts.load(),
                  gr32(base, GPU_CP_RB_WPTR) & g_gpu.ring_mask.load(), g_gpu.ring_read.load(),
                  g_gpu.writeback_virt.load() ? gr32(base, g_gpu.writeback_virt.load()) : 0,
                  g_gpu.vblanks.load());
              std::fprintf(stderr, "[CANVAS2] 16944=%x 16952=%x 16960=%x 16968=%x 16972=%x 16976=%x 17108=%x 17112=%x 11016=%x 11148=%x 13832=%x\n",
                  gr32(base, canvas + 16944), gr32(base, canvas + 16952), gr32(base, canvas + 16960),
                  gr32(base, canvas + 16968), gr32(base, canvas + 16972), gr32(base, canvas + 16976),
                  gr32(base, canvas + 17108), gr32(base, canvas + 17112),
                  gr32(base, canvas + 11016), gr32(base, canvas + 11148), gr32(base, canvas + 13832));
              std::fflush(stderr);
          }
      }
    }
    uint32_t flags = ctx.r4.u32;
    uint32_t state_ptr = ctx.r5.u32;
    if ((flags & 0xFF) && (flags & 1) == 0) { ctx.r3.u64 = 0x48Full; return; }
    if (state_ptr) {
        for (int i = 0; i < 4; i++) gw32(base, state_ptr + i * 4, 0);
        // Simple scripted input pulse so a front-end "press button" prompt can advance.
        uint64_t ms = GetTickCount64();
        static const uint64_t t0 = ms;
        uint64_t elapsed = ms - t0;
        uint16_t buttons = 0;
        uint16_t thumb_ly = 0;
        static const std::string iscript = []() {
            const char* e = std::getenv("MGS_INPUT_SCRIPT");
            return e ? std::string(e) : std::string();
        }();
        std::string live_script;
        const char* live_path = std::getenv("MGS_LIVE_INPUT_FILE");
        if (live_path && *live_path) {
            static uint64_t last_rd = 0;
            static std::string cached;
            uint64_t nowt = GetTickCount64();
            if (nowt - last_rd > 20) {
                last_rd = nowt;
                FILE* f = std::fopen(live_path, "rb");
                if (f) {
                    char buf[65536];
                    size_t n = std::fread(buf, 1, sizeof(buf) - 1, f);
                    std::fclose(f);
                    cached.assign(buf, n);
                } else cached.clear();
            }
            live_script = cached;
        }
        const std::string& cur_script = live_path && *live_path ? live_script : iscript;
        if (!cur_script.empty()) {
            const char* p = cur_script.c_str();
            while (*p) {
                unsigned long long st = 0, du = 0; unsigned btn = 0, ly = 0; int consumed = 0;
                int n = std::sscanf(p, "%llu,%llu,%x,%x%n", &st, &du, &btn, &ly, &consumed);
                if (n >= 3 && consumed > 0) {
                    if (elapsed >= st && elapsed < st + du) {
                        buttons |= (uint16_t)btn;
                        if (ly) thumb_ly = (uint16_t)ly;
                    }
                    p += consumed;
                    while (*p == ';' || *p == ',' || *p == ' ') p++;
                } else break;
            }
        } else if (!(live_path && *live_path) && elapsed < 150000) {
            uint32_t phase = (uint32_t)((ms / 2500) % 4);
            if (phase == 0) buttons = 0x0020;
            else if (phase == 1) buttons = 0x1000;
            else if (phase == 2) buttons = 0x0010;
        } else if (!(live_path && *live_path)) {
            static bool logged_late = false;
            if (!logged_late) { logged_late = true; std::fprintf(stderr, "[INPUT] late mode enabled at %llums\n", (unsigned long long)elapsed); std::fflush(stderr); }
            uint64_t cyc = elapsed % 32000;
            if (cyc < 2000) buttons = 0x0010;                       // Start: open pause menu
            else if (cyc >= 4000 && cyc < 6000) buttons = 0x1000;   // A (confirm default item)
            else if (cyc >= 8000 && cyc < 10000) { buttons = 0; thumb_ly = 0x8000; } // stick down
            else if (cyc >= 12000 && cyc < 14000) buttons = 0x1000; // A: confirm SKIP
            else if (cyc >= 18000 && cyc < 20000) buttons = 0x0020; // Back: alternate pause
            else if (cyc >= 22000 && cyc < 24000) buttons = 0x1000;
            else if (cyc >= 26000 && cyc < 28000) { buttons = 0; thumb_ly = 0x8000; }
            else if (cyc >= 30000 && cyc < 32000) buttons = 0x1000;
        }
        static const bool scripted_input = (std::getenv("MGS_NOINPUT") == nullptr);
        if (scripted_input && ctx.r3.u32 == 0 && (buttons || thumb_ly)) {
            static std::atomic<int> shown{0};
            if (shown.fetch_add(1) < 3) {
                std::fprintf(stderr, "[INPUT] user0 buttons=%04x elapsed=%llu\n", buttons, (unsigned long long)elapsed);
                std::fflush(stderr);
            }
            base[state_ptr + 4] = (uint8_t)(buttons >> 8);
            base[state_ptr + 5] = (uint8_t)(buttons & 0xFF);
            if (thumb_ly) { base[state_ptr + 10] = (uint8_t)(thumb_ly >> 8); base[state_ptr + 11] = (uint8_t)(thumb_ly & 0xFF); }
        }
        gw32(base, state_ptr + 0, (uint32_t)ms);
    }
    ctx.r3.u64 = 0;
}
void __imp__XamInputSetState(PPCContext& __restrict ctx, uint8_t* base) {
    (void)base; hle_note(__FUNCTION__); ctx.r3.u64 = 0;
}
void __imp__XamLoaderGetLaunchData(PPCContext& __restrict ctx, uint8_t* base) {
    (void)base; hle_note(__FUNCTION__);
    ctx.r3.u64 = 1168; // ERROR_NOT_FOUND
}
void __imp__XamLoaderGetLaunchDataSize(PPCContext& __restrict ctx, uint8_t* base) {
    hle_note(__FUNCTION__);
    if (ctx.r3.u32) gw32(base, ctx.r3.u32, 0);
    ctx.r3.u64 = 1168; // ERROR_NOT_FOUND: no launch data
}
void __imp__XamLoaderLaunchTitle(PPCContext& __restrict ctx, uint8_t* base) { (void)base; hle_note(__FUNCTION__); ctx.r3.u64 = 0; }
void __imp__XamLoaderSetLaunchData(PPCContext& __restrict ctx, uint8_t* base) { (void)base; hle_note(__FUNCTION__); ctx.r3.u64 = 0; }
void __imp__XamLoaderTerminateTitle(PPCContext& __restrict ctx, uint8_t* base) { (void)base; hle_note(__FUNCTION__); ctx.r3.u64 = 0; }
void __imp__XamLrcEncryptDecryptTitleMessage(PPCContext& __restrict ctx, uint8_t* base) { (void)base; hle_note(__FUNCTION__); ctx.r3.u64 = 0; }
void __imp__XamLrcLogError(PPCContext& __restrict ctx, uint8_t* base) { (void)base; hle_note(__FUNCTION__); ctx.r3.u64 = 0; }
void __imp__XamLrcLogSessionSummary(PPCContext& __restrict ctx, uint8_t* base) { (void)base; hle_note(__FUNCTION__); ctx.r3.u64 = 0; }
void __imp__XamLrcSetTitlePort(PPCContext& __restrict ctx, uint8_t* base) { (void)base; hle_note(__FUNCTION__); ctx.r3.u64 = 0; }
void __imp__XamLrcVerifyClientId(PPCContext& __restrict ctx, uint8_t* base) { (void)base; hle_note(__FUNCTION__); ctx.r3.u64 = 0; }
void __imp__XamNotifyCreateListener(PPCContext& __restrict ctx, uint8_t* base) {
    hle_note(__FUNCTION__);
    uint32_t mask = ctx.r3.u32, max_version = ctx.r4.u32;
    auto o = ce_make_obj(GKind::Event, 0, 0);
    o->manual_reset = true;
    o->signaled = false;
    ce_init_dispatch_header(*o, base, 0);
    std::fprintf(stderr, "[NOTIFY] CreateListener mask=%08x ver=%u -> handle=%x\n", mask, max_version, o->handle);
    std::fflush(stderr);
    ctx.r3.u64 = o->handle;
}
void __imp__XamQueryLiveHiveA(PPCContext& __restrict ctx, uint8_t* base) { (void)base; hle_note(__FUNCTION__); ctx.r3.u64 = 0; }
void __imp__XamResetInactivity(PPCContext& __restrict ctx, uint8_t* base) { (void)base; hle_note(__FUNCTION__); ctx.r3.u64 = 0; }
void __imp__XamSessionCreateHandle(PPCContext& __restrict ctx, uint8_t* base) { (void)base; hle_note(__FUNCTION__); ctx.r3.u64 = 0; }
void __imp__XamSessionRefObjByHandle(PPCContext& __restrict ctx, uint8_t* base) { (void)base; hle_note(__FUNCTION__); ctx.r3.u64 = 0; }
void __imp__XamShowAchievementsUI(PPCContext& __restrict ctx, uint8_t* base) { (void)base; hle_note(__FUNCTION__); ctx.r3.u64 = 0; }
void __imp__XamShowDeviceSelectorUI(PPCContext& __restrict ctx, uint8_t* base) {
    hle_note(__FUNCTION__);
    uint32_t device_id_ptr = ctx.r7.u32;
    uint32_t overlapped = ctx.r8.u32;
    if (device_id_ptr) gw32(base, device_id_ptr, 1); // 0x00000001 = HDD
    if (overlapped) {
        gw32(base, overlapped + 0, 0);
        gw32(base, overlapped + 4, 0);
        gw32(base, overlapped + 8, 0);
        gw32(base, overlapped + 12, 0);
    }
    std::fprintf(stderr, "[STORAGE] XamShowDeviceSelectorUI user=%u type=%u flags=%u devptr=%08x ov=%08x -> HDD(1), status=997\n",
        ctx.r3.u32, ctx.r4.u32, ctx.r5.u32, device_id_ptr, overlapped);
    std::fflush(stderr);
    ctx.r3.u64 = 997; // X_ERROR_IO_PENDING, expected by the title's wrapper
}
void __imp__XamShowGamerCardUIForXUID(PPCContext& __restrict ctx, uint8_t* base) { (void)base; hle_note(__FUNCTION__); ctx.r3.u64 = 0; }
void __imp__XamShowKeyboardUI(PPCContext& __restrict ctx, uint8_t* base) { (void)base; hle_note(__FUNCTION__); ctx.r3.u64 = 0; }
void __imp__XamShowMarketplaceDownloadItemsUI(PPCContext& __restrict ctx, uint8_t* base) { (void)base; hle_note(__FUNCTION__); ctx.r3.u64 = 0; }
void __imp__XamShowMessageBoxUI(PPCContext& __restrict ctx, uint8_t* base) { (void)base; hle_note(__FUNCTION__); ctx.r3.u64 = 0; }
void __imp__XamShowMessageBoxUIEx(PPCContext& __restrict ctx, uint8_t* base) { (void)base; hle_note(__FUNCTION__); ctx.r3.u64 = 0; }
void __imp__XamShowSigninUI(PPCContext& __restrict ctx, uint8_t* base) { (void)base; hle_note(__FUNCTION__); ctx.r3.u64 = 0; }
void __imp__XamTaskSchedule(PPCContext& __restrict ctx, uint8_t* base) { (void)base; hle_note(__FUNCTION__); ctx.r3.u64 = 0; }
void __imp__XamUserAreUsersFriends(PPCContext& __restrict ctx, uint8_t* base) { (void)base; hle_note(__FUNCTION__); ctx.r3.u64 = 0; }
void __imp__XamUserCheckPrivilege(PPCContext& __restrict ctx, uint8_t* base) {
    hle_note(__FUNCTION__);
    if (ctx.r5.u32) gw32(base, ctx.r5.u32, 0);
    ctx.r3.u64 = 0;
}
void __imp__XamUserCreateStatsEnumerator(PPCContext& __restrict ctx, uint8_t* base) { (void)base; hle_note(__FUNCTION__); ctx.r3.u64 = 0; }
void __imp__XamUserGetDeviceContext(PPCContext& __restrict ctx, uint8_t* base) { (void)base; hle_note(__FUNCTION__); ctx.r3.u64 = 0; }
void __imp__XamUserGetMembershipTierFromXUID(PPCContext& __restrict ctx, uint8_t* base) { (void)base; hle_note(__FUNCTION__); ctx.r3.u64 = 0; }
void __imp__XamUserGetOnlineCountryFromXUID(PPCContext& __restrict ctx, uint8_t* base) { (void)base; hle_note(__FUNCTION__); ctx.r3.u64 = 0; }
void __imp__XamUserGetSigninInfo(PPCContext& __restrict ctx, uint8_t* base) {
    hle_note(__FUNCTION__);
    uint32_t user = ctx.r3.u32, info = ctx.r5.u32;
    if (!info) { ctx.r3.u64 = 0x80070057ull; return; }
    for (uint32_t off = 0; off < 40; off += 4) gw32(base, info + off, 0);
    if (user != 0) { ctx.r3.u64 = 0x80070534ull; return; }
    gw64(base, info + 0, 0x0001000000000001ull);
    gw32(base, info + 12, 1); // XUSER_SIGNIN_STATE_SIGNED_IN_LOCAL
    const char* nm = "Player";
    for (uint32_t i = 0; nm[i] && i < 15; i++) gw16(base, info + 24 + i * 2, (uint16_t)(uint8_t)nm[i]);
    ctx.r3.u64 = 0;
}
void __imp__XamUserGetSigninState(PPCContext& __restrict ctx, uint8_t* base) {
    (void)base; hle_note(__FUNCTION__);
    ctx.r3.u64 = (ctx.r3.u32 == 0) ? 1 : 0; // user 0 signed in locally
}
void __imp__XamUserGetXUID(PPCContext& __restrict ctx, uint8_t* base) { (void)base; hle_note(__FUNCTION__); ctx.r3.u64 = 0; }
void __imp__XamUserReadProfileSettings(PPCContext& __restrict ctx, uint8_t* base) {
    hle_note(__FUNCTION__);
    // 9-arg form (XamUserReadProfileSettings):
    //   r3  title_id
    //   r4  user_index
    //   r5  xuid_count
    //   r6  xuids
    //   r7  setting_count
    //   r8  setting_ids
    //   r9  buffer_size_ptr
    //   r10 buffer_ptr
    uint32_t user_index = ctx.r4.u32;
    uint32_t setting_count = ctx.r7.u32;
    uint32_t setting_ids = ctx.r8.u32;
    uint32_t buffer_size_ptr = ctx.r9.u32;
    uint32_t buffer_ptr = ctx.r10.u32;
    if (setting_count < 1 || setting_count > 32 || !buffer_size_ptr) {
        ctx.r3.u64 = 0x80070057u; // X_ERROR_INVALID_PARAMETER
        return;
    }
    uint32_t needed = 8u + setting_count * 40u;
    uint32_t buffer_size = gr32(base, buffer_size_ptr);
    if (!buffer_ptr || buffer_size < needed) {
        gw32(base, buffer_size_ptr, needed);
        ctx.r3.u64 = 0x8007007Au; // X_ERROR_INSUFFICIENT_BUFFER
        return;
    }
    if (!setting_ids) {
        ctx.r3.u64 = 0x80070057u;
        return;
    }
    for (uint32_t i = 0; i < needed; ++i) base[buffer_ptr + i] = 0;
    // X_USER_READ_PROFILE_SETTINGS { setting_count; settings_ptr; }
    gw32(base, buffer_ptr + 0, setting_count);
    gw32(base, buffer_ptr + 4, buffer_ptr + 8);
    for (uint32_t i = 0; i < setting_count; ++i) {
        uint32_t sid = gr32(base, setting_ids + i * 4u);
        uint32_t e = buffer_ptr + 8u + i * 40u;
        // X_USER_PROFILE_SETTING (40 bytes):
        //   +0 from, +4 unk04, +8 user_index/xuid, +16 setting_id,
        //   +20 unk14, +24 data { type(u8), unk[3], unk_4(u32), value(u32) }
        gw32(base, e + 0, 1u);
        gw32(base, e + 8, user_index);
        gw32(base, e + 16, sid);
        base[e + 24] = 1;            // data.type = INT32
        gw32(base, e + 32, 0u);      // data.s32 = 0
    }
    ctx.r3.u64 = 0; // X_ERROR_SUCCESS
}
void __imp__XamVoiceIsActiveProcess(PPCContext& __restrict ctx, uint8_t* base) { (void)base; hle_note(__FUNCTION__); ctx.r3.u64 = 0; }
void __imp__XampXAuthGetTitleBuffer(PPCContext& __restrict ctx, uint8_t* base) { (void)base; hle_note(__FUNCTION__); ctx.r3.u64 = 0; }
void __imp__XampXAuthIsLocalSocketAllowed(PPCContext& __restrict ctx, uint8_t* base) { (void)base; hle_note(__FUNCTION__); ctx.r3.u64 = 0; }
void __imp__XampXAuthShutdown(PPCContext& __restrict ctx, uint8_t* base) { (void)base; hle_note(__FUNCTION__); ctx.r3.u64 = 0; }
void __imp__XampXAuthStartup(PPCContext& __restrict ctx, uint8_t* base) { (void)base; hle_note(__FUNCTION__); ctx.r3.u64 = 0; }
void __imp__XexCheckExecutablePrivilege(PPCContext& __restrict ctx, uint8_t* base) { (void)base; hle_note(__FUNCTION__); ctx.r3.u64 = 0; }
void __imp__XexGetModuleHandle(PPCContext& __restrict ctx, uint8_t* base) {
    hle_note(__FUNCTION__);
    if (ctx.r4.u32) gw32(base, ctx.r4.u32, 0x80000001u);
    ctx.r3.u64 = 0;
}
void __imp__XexGetProcedureAddress(PPCContext& __restrict ctx, uint8_t* base) { (void)base; hle_note(__FUNCTION__); ctx.r3.u64 = 0; }
void __imp__XexLoadImage(PPCContext& __restrict ctx, uint8_t* base) { (void)base; hle_note(__FUNCTION__); ctx.r3.u64 = 0; }
void __imp__XexUnloadImage(PPCContext& __restrict ctx, uint8_t* base) { (void)base; hle_note(__FUNCTION__); ctx.r3.u64 = 0; }
void __imp____C_specific_handler(PPCContext& __restrict ctx, uint8_t* base) { (void)base; hle_note(__FUNCTION__); ctx.r3.u64 = 0; }
void __imp____imp__(PPCContext& __restrict ctx, uint8_t* base) { (void)base; hle_note(__FUNCTION__); ctx.r3.u64 = 0; }
void __imp___snprintf(PPCContext& __restrict ctx, uint8_t* base) { (void)base; hle_note(__FUNCTION__); ctx.r3.u64 = 0; }
void __imp___vsnprintf(PPCContext& __restrict ctx, uint8_t* base) { (void)base; hle_note(__FUNCTION__); ctx.r3.u64 = 0; }
void __imp__audio_xaudio_xma(PPCContext& __restrict ctx, uint8_t* base) { (void)base; hle_note(__FUNCTION__); ctx.r3.u64 = 0; }
void __imp__content_save(PPCContext& __restrict ctx, uint8_t* base) { (void)base; hle_note(__FUNCTION__); ctx.r3.u64 = 0; }
void __imp__cpp(PPCContext& __restrict ctx, uint8_t* base) { (void)base; hle_note(__FUNCTION__); ctx.r3.u64 = 0; }
void __imp__fs_nt(PPCContext& __restrict ctx, uint8_t* base) { (void)base; hle_note(__FUNCTION__); ctx.r3.u64 = 0; }
void __imp__generated(PPCContext& __restrict ctx, uint8_t* base) { (void)base; hle_note(__FUNCTION__); ctx.r3.u64 = 0; }
void __imp__imports(PPCContext& __restrict ctx, uint8_t* base) { (void)base; hle_note(__FUNCTION__); ctx.r3.u64 = 0; }
void __imp__input(PPCContext& __restrict ctx, uint8_t* base) { (void)base; hle_note(__FUNCTION__); ctx.r3.u64 = 0; }
void __imp__kernel_xam_other(PPCContext& __restrict ctx, uint8_t* base) { (void)base; hle_note(__FUNCTION__); ctx.r3.u64 = 0; }
void __imp__mgs5(PPCContext& __restrict ctx, uint8_t* base) { (void)base; hle_note(__FUNCTION__); ctx.r3.u64 = 0; }
void __imp__network(PPCContext& __restrict ctx, uint8_t* base) { (void)base; hle_note(__FUNCTION__); ctx.r3.u64 = 0; }
void __imp__ppc_func_mapping(PPCContext& __restrict ctx, uint8_t* base) { (void)base; hle_note(__FUNCTION__); ctx.r3.u64 = 0; }
void __imp__pro(PPCContext& __restrict ctx, uint8_t* base) { (void)base; hle_note(__FUNCTION__); ctx.r3.u64 = 0; }
void __imp__recomp(PPCContext& __restrict ctx, uint8_t* base) { (void)base; hle_note(__FUNCTION__); ctx.r3.u64 = 0; }
void __imp__sprintf(PPCContext& __restrict ctx, uint8_t* base) { (void)base; hle_note(__FUNCTION__); ctx.r3.u64 = 0; }
void __imp__symbols(PPCContext& __restrict ctx, uint8_t* base) { (void)base; hle_note(__FUNCTION__); ctx.r3.u64 = 0; }
void __imp__unique(PPCContext& __restrict ctx, uint8_t* base) { (void)base; hle_note(__FUNCTION__); ctx.r3.u64 = 0; }
struct JobTraceSig {
    uint32_t vt, ex, f8, f10, f18, f1c, f24, deref8;
    unsigned long long n;
};
static std::mutex g_job_trace_mu;
static JobTraceSig g_job_trace[128];
static int g_job_trace_n = 0;
static unsigned long long g_job_trace_total = 0;
void hle_job_trace(uint8_t* base, uint32_t job) {
    if (!base || job < 0x40000000u || job >= 0x60000000u) return;
    if (tls_cur) { tls_cur->last_job = job; if (tls_cur->self) tls_cur->self->last_job.store(job); }
    std::lock_guard<std::mutex> lk(g_job_trace_mu);
    unsigned long long total = ++g_job_trace_total;
    uint32_t vt = gr32(base, job);
    uint32_t ex = (vt >= 0x82000000u && vt < 0x86000000u) ? gr32(base, vt + 8) : 0;
    uint32_t f8 = gr32(base, job + 8), f10 = gr32(base, job + 16);
    uint32_t f18 = gr32(base, job + 24), f1c = gr32(base, job + 28);
    uint32_t f24 = gr32(base, job + 36);
    uint32_t deref8 = (f8 >= 0x82000000u && f8 < 0x86000000u) ? gr32(base, f8) : 0;
    for (int i = 0; i < g_job_trace_n; i++) {
        auto& s = g_job_trace[i];
        if (s.vt == vt && s.ex == ex && s.f8 == f8 && s.f10 == f10 && s.f18 == f18 && s.f1c == f1c) {
            s.n++;
            return;
        }
    }
    if (g_job_trace_n < 128) {
        auto& s = g_job_trace[g_job_trace_n++];
        s = { vt, ex, f8, f10, f18, f1c, f24, deref8, 1 };
        std::fprintf(stderr, "[JOB #%llu] job=%08x vt=%08x ex=%08x f8=%08x d8=%08x f10=%08x f14=%08x f18=%08x f1c=%08x f20=%08x f24=%08x f28=%08x f2c=%08x f30=%08x f34=%08x\n",
            total, job, vt, ex, f8, deref8, f10, gr32(base, job + 20), f18, f1c,
            gr32(base, job + 32), f24, gr32(base, job + 40), gr32(base, job + 44),
            gr32(base, job + 48), gr32(base, job + 52));
        std::fflush(stderr);
    }
}

static std::atomic<int> g_fprobe_n{0};
void hle_fence_probe(uint8_t* base, uint32_t r3, uint32_t r4, uint32_t r5, uint32_t r9, uint32_t r30) {
    int n = g_fprobe_n.fetch_add(1);
    if (n >= 128) return;
    uint32_t cnt = gr32(base, r30 + 124), arr = gr32(base, r30 + 132);
    std::fprintf(stderr, "[FPROBE #%d] tid=%u job=%08x r9=%08x wl=%08x f112=%08x fence=%08x mask=%08x builder=%08x cnt=%u arr=%08x | r9:", n,
        tls_cur ? tls_cur->tid : 0u, tls_cur ? tls_cur->last_job : 0u, r9, r4, gr32(base, r9 + 112), r3, r5, r30, cnt, arr);
    for (int k = 0; k < 8; k++) std::fprintf(stderr, " %08x", gr32(base, r9 + 4 * k));
    std::fprintf(stderr, " | wl:");
    for (int k = 0; k < 8; k++) std::fprintf(stderr, " %08x", gr32(base, r4 + 4 * k));
    uint32_t dev = 0x40020980u;
    std::fprintf(stderr, " | dev: 3660=%08x 3664=%08x 3668=%08x 366c=%08x 3670=%08x 3674=%08x 3bcc=%08x 3bd0=%08x 3bd4=%08x 3bd8=%08x 3bdc=%08x 3be0=%08x 3be4=%08x 3be8=%08x 3bec=%08x\n",
        gr32(base, dev + 0x3660), gr32(base, dev + 0x3664), gr32(base, dev + 0x3668),
        gr32(base, dev + 0x366c), gr32(base, dev + 0x3670), gr32(base, dev + 0x3674),
        gr32(base, dev + 0x3bcc), gr32(base, dev + 0x3bd0), gr32(base, dev + 0x3bd4),
        gr32(base, dev + 0x3bd8), gr32(base, dev + 0x3bdc), gr32(base, dev + 0x3be0),
        gr32(base, dev + 0x3be4), gr32(base, dev + 0x3be8), gr32(base, dev + 0x3bec));
    std::fflush(stderr);
}

void hle_alloc2_probe(uint8_t* base, uint32_t dev, uint32_t ret) {
    static std::atomic<int> n{0};
    if (n.fetch_add(1) >= 64) return;
    std::fprintf(stderr, "[ALLOC2] tid=%u dev=%08x ret=%08x | dev: 30=%08x 34=%08x 38=%08x 3660=%08x 3664=%08x 3668=%08x 366c=%08x 3670=%08x 3674=%08x 3bcc=%08x 3bd0=%08x 3bd4=%08x 3bd8=%08x 3bdc=%08x 3be0=%08x 3be4=%08x 3be8=%08x 3bec=%08x\n",
        tls_cur ? tls_cur->tid : 0u, dev, ret,
        gr32(base, dev + 0x30), gr32(base, dev + 0x34), gr32(base, dev + 0x38),
        gr32(base, dev + 0x3660), gr32(base, dev + 0x3664), gr32(base, dev + 0x3668),
        gr32(base, dev + 0x366c), gr32(base, dev + 0x3670), gr32(base, dev + 0x3674),
        gr32(base, dev + 0x3bcc), gr32(base, dev + 0x3bd0), gr32(base, dev + 0x3bd4),
        gr32(base, dev + 0x3bd8), gr32(base, dev + 0x3bdc), gr32(base, dev + 0x3be0),
        gr32(base, dev + 0x3be4), gr32(base, dev + 0x3be8), gr32(base, dev + 0x3bec));
    uint32_t rec = gr32(base, dev + 0x3660);
    if (rec) {
        std::fprintf(stderr, "        REC=%08x: 152=%08x 164=%08x 168=%08x 16c=%08x 170=%08x 174=%08x 178=%08x 17c=%08x 180=%08x\n",
            rec, gr32(base, rec + 152), gr32(base, rec + 164), gr32(base, rec + 168),
            gr32(base, rec + 172), gr32(base, rec + 176), gr32(base, rec + 180),
            gr32(base, rec + 184), gr32(base, rec + 188), gr32(base, rec + 192));
    }
    std::fflush(stderr);
}

static thread_local uint32_t tl_waitstk[512];
static thread_local int tl_waitdep = 0;
static thread_local int tl_waitcycle_printed = 0;
void hle_waitprobe_enter(uint8_t* base, uint32_t a, uint32_t b, uint32_t c) {
    (void)base;
    int d = tl_waitdep;
    if (d < 512) tl_waitstk[d] = b;
    tl_waitdep = d + 1;
    int found = -1;
    for (int i = 0; i < d && i < 512; i++) {
        if (tl_waitstk[i] == b) { found = i; break; }
    }
    if (found >= 0 && tl_waitcycle_printed < 8) {
        tl_waitcycle_printed++;
        std::fprintf(stderr, "[WAITCYCLE] tid=%u job=%08x dep=%d dup=%08x at=%d a=%08x c=%08x chain:",
            tls_cur ? tls_cur->tid : 0u, tls_cur ? tls_cur->last_job : 0u, d + 1, b, found, a, c);
        for (int i = 0; i <= d && i < 64; i++) std::fprintf(stderr, " %08x", tl_waitstk[i]);
        std::fprintf(stderr, "\n");
        for (int i = 0; i <= d && i < 40; i++) {
            uint32_t q = tl_waitstk[i];
            uint32_t w0 = gr32(base, q), cnt = gr32(base, q + 4), e0 = gr32(base, q + 8);
            uint32_t p0 = (e0 << 2) & 0xFFFFFFFC;
            uint32_t hdr = gr32(base, p0), child = gr32(base, p0 + 112);
            std::fprintf(stderr, "   [%2d] q=%08x w0=%08x cnt=%08x e0=%08x p0=%08x hdr=%08x child=%08x\n",
                i, q, w0, cnt, e0, p0, hdr, child);
        }
        std::fflush(stderr);
    }
}
void hle_dbg_val(const char* tag, uint32_t v) {
    std::fprintf(stderr, "[DBGV] %s=%08x\n", tag, v);
    std::fflush(stderr);
}
void hle_waitprobe_exit() {
    if (tl_waitdep > 0) tl_waitdep--;
}

struct CallTraceSig { const char* tag; uint32_t lr; unsigned long long n; };
static std::mutex g_call_trace_mu;
static CallTraceSig g_call_trace[128];
static int g_call_trace_n = 0;
void hle_trace_call(const char* tag, uint8_t* base, uint32_t lr, uint32_t r3, uint32_t r4, uint32_t r5, uint32_t r6) {
    (void)base;
    std::lock_guard<std::mutex> lk(g_call_trace_mu);
    for (int i = 0; i < g_call_trace_n; i++) {
        if (g_call_trace[i].tag == tag && g_call_trace[i].lr == lr) {
            unsigned long long n = ++g_call_trace[i].n;
            if (n <= 3 || n == 10 || n == 100 || (n % 1000) == 0) {
                std::fprintf(stderr, "[CALL %s] #%llu lr=%08x r3=%08x r4=%08x r5=%08x r6=%08x\n", tag, n, lr, r3, r4, r5, r6);
                std::fflush(stderr);
            }
            return;
        }
    }
    if (g_call_trace_n < 128) {
        g_call_trace[g_call_trace_n++] = { tag, lr, 1 };
        std::fprintf(stderr, "[CALL %s] #1 lr=%08x r3=%08x r4=%08x r5=%08x r6=%08x\n", tag, lr, r3, r4, r5, r6);
        std::fflush(stderr);
    }
}

int hle_host_tids(uint32_t* out, int cap) {
    int n = 0;
    std::lock_guard<std::mutex> lk(g_obj_mu);
    for (auto& t : g_ce_threads) {
        if (t->exited || !t->host_tid) continue;
        if (n < cap) out[n++] = t->host_tid;
    }
    return n;
}

void hle_dump_threads() {
    std::fprintf(stderr, "[threads]");
    {
        std::lock_guard<std::mutex> lk(g_obj_mu);
        for (auto& t : g_ce_threads) {
            PPCContext* c = t->ctx;
            std::fprintf(stderr, " %u%s lr=%08x r1=%08x r3=%08x r4=%08x r5=%08x r27=%08x r28=%08x r29=%08x r30=%08x r31=%08x job=%08x;",
                t->tid, t->exited ? "(x)" : "",
                c ? (unsigned)c->lr : 0u, c ? (unsigned)c->r1.u32 : 0u,
                c ? (unsigned)c->r3.u32 : 0u, c ? (unsigned)c->r4.u32 : 0u,
                c ? (unsigned)c->r5.u32 : 0u, c ? (unsigned)c->r27.u32 : 0u,
                c ? (unsigned)c->r28.u32 : 0u, c ? (unsigned)c->r29.u32 : 0u,
                c ? (unsigned)c->r30.u32 : 0u, c ? (unsigned)c->r31.u32 : 0u,
                t->last_job.load());
            if (t->tid == 4122 && c) {
                std::fprintf(stderr, "\n  [SWAPREGS] lr=%08x ctr=%08x r4=%08x r5=%08x r6=%08x r7=%08x r8=%08x r9=%08x r10=%08x r11=%08x r12=%08x r27=%08x r28=%08x r29=%08x r31=%08x\n",
                    (unsigned)c->lr, (unsigned)c->ctr.u32, (unsigned)c->r4.u32, (unsigned)c->r5.u32,
                    (unsigned)c->r6.u32, (unsigned)c->r7.u32, (unsigned)c->r8.u32, (unsigned)c->r9.u32,
                    (unsigned)c->r10.u32, (unsigned)c->r11.u32, (unsigned)c->r12.u32,
                    (unsigned)c->r27.u32, (unsigned)c->r28.u32, (unsigned)c->r29.u32, (unsigned)c->r31.u32);
            }
        }
    }
    std::fprintf(stderr, "\n");
    if (g_hle_base) {
        std::lock_guard<std::mutex> lk(g_obj_mu);
        for (auto& t : g_ce_threads) {
            if (!t->exited) {
                unsigned long long hc = t->hle_stats ? t->hle_stats->calls : 0;
                const char* ln = t->hle_stats ? t->hle_stats->last : nullptr;
                if (hc) {
                    unsigned long long cpu_ms = 0;
                    if (t->host_tid) {
                        HANDLE ht = OpenThread(THREAD_QUERY_LIMITED_INFORMATION, FALSE, t->host_tid);
                        if (ht) {
                            FILETIME ct{}, et{}, kt{}, ut{};
                            if (GetThreadTimes(ht, &ct, &et, &kt, &ut)) {
                                auto ft64 = [](const FILETIME& f) { return ((uint64_t)f.dwHighDateTime << 32) | f.dwLowDateTime; };
                                cpu_ms = (ft64(kt) + ft64(ut)) / 10000ull;
                            }
                            CloseHandle(ht);
                        }
                    }
                    std::fprintf(stderr, "  hc %u: %llu cpu=%llums last=%s recent=", t->tid, hc, cpu_ms, ln ? ln : "?");
                    if (t->hle_stats) {
                        unsigned p = t->hle_stats->recent_pos;
                        for (unsigned j = 0; j < 8; j++) {
                            const char* rn = t->hle_stats->recent[(p - 8 + j) & 15];
                            std::fprintf(stderr, "%s%s", j ? "," : "", rn ? rn : "-");
                        }
                    }
                    std::fprintf(stderr, "\n");
                    if (t->hle_stats) {
                        auto* s = t->hle_stats;
                        std::fprintf(stderr, "  st %u: ny=%llu/%.0fms kd=%llu(kd0=%llu)/%.0fms w1=%llu(blk=%llu)/%.0fms wm=%llu(blk=%llu)/%.0fms\n",
                            t->tid, s->nyield_calls, s->nyield_ns / 1e6, s->kdelay_calls, s->kdelay0_calls, s->kdelay_ns / 1e6,
                            s->wait1_calls, s->wait1_block_calls, s->wait1_block_ns / 1e6,
                            s->waitm_calls, s->waitm_block_calls, s->waitm_block_ns / 1e6);
                    }
                }
            }
        }
        for (auto& t : g_ce_threads) {
            if (t->exited || !t->ctx) continue;
            uint32_t sp = t->ctx->r1.u32;
            if (sp < 0x40000000u || sp >= 0x90000000u) continue;
            std::fprintf(stderr, "  bt %u:", t->tid);
            for (int k = 0; k < 40; k++) {
                uint32_t next = gr32(g_hle_base, sp);
                if (next <= sp || next >= 0x100000000u) { std::fprintf(stderr, " [%08x]", sp); break; }
                uint32_t saved_lr = gr32(g_hle_base, next - 8);
                std::fprintf(stderr, " %08x", saved_lr);
                if (!saved_lr) break;
                sp = next;
            }
            std::fprintf(stderr, "\n");
        }
        std::fflush(stderr);
    }
}


extern "C" void hle_watch_dynamic(uint32_t guest_addr);

extern "C" void sb_trace(uint8_t* base, int id, uint32_t a, uint32_t b, uint32_t c, uint32_t d) {
    static int cnt[64] = {};
    auto r32 = [&](uint32_t va) -> uint32_t {
        const uint8_t* p = base + va;
        return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | (uint32_t)p[3];
    };
    if (id == 40 && a >= 0x40000000u && a < 0x8b000000u) {
        static uint32_t l16 = 0xdeadbeefu, l20 = 0xdeadbeefu;
        uint32_t v16 = r32(a + 16), v20 = r32(a + 20);
        if (v16 == l16 && v20 == l20) return;
        l16 = v16; l20 = v20;
        std::fprintf(stderr, "[SB40] obj=%08x f16=%u f20=%u\n", a, v16, v20);
        std::fflush(stderr);
        return;
    }
    if (id == 62) {
        uint32_t pkg = a;
        if (pkg < 0x40000000u || pkg >= 0x8b000000u) return;
        uint32_t blk = r32(pkg + 16);
        if (blk < 0x40000000u || blk >= 0x8b000000u) return;
        uint32_t grp = r32(blk + 92);
        int slot = -1;
        uint32_t scnt = r32(0x8429EED0u);
        if (scnt > 32) scnt = 32;
        for (uint32_t i = 0; i < scnt; i++) {
            uint32_t sb = r32(0x8429EEB0u + 4u * i);
            if (sb >= 0x40000000u && sb < 0x8b000000u && r32(sb + 36) == grp) { slot = (int)i; break; }
        }
        if (slot < 0) return;
        uint32_t st = r32(pkg + 32), mgr = r32(pkg + 208);
        uint32_t m128 = (mgr >= 0x40000000u && mgr < 0x8b000000u) ? r32(mgr + 128) : 0;
        uint32_t m136 = (mgr >= 0x40000000u && mgr < 0x8b000000u) ? r32(mgr + 136) : 0;
        uint32_t m160 = (mgr >= 0x40000000u && mgr < 0x8b000000u) ? r32(mgr + 160) : 0;
        uint32_t m164 = (mgr >= 0x40000000u && mgr < 0x8b000000u) ? r32(mgr + 164) : 0;
        uint32_t m168 = (mgr >= 0x40000000u && mgr < 0x8b000000u) ? r32(mgr + 168) : 0;
        uint32_t f20 = r32(pkg + 20), f40 = r32(pkg + 40);
        static uint32_t lk[64] = {}, lv[64][8] = {};
        static int nl = 0, printed = 0;
        uint32_t cur[6] = {st, mgr, m128, m136, f40, f20};
        int k = -1;
        for (int i = 0; i < nl; i++) if (lk[i] == pkg) { k = i; break; }
        if (k < 0 && nl < 64) { k = nl++; lk[k] = pkg; for (int t = 0; t < 6; t++) lv[k][t] = 0xffffffffu; }
        if (k >= 0) {
            bool same = true;
            for (int t = 0; t < 6; t++) if (lv[k][t] != cur[t]) { same = false; break; }
            if (same) return;
            for (int t = 0; t < 6; t++) lv[k][t] = cur[t];
        }
        if (printed >= 600) return;
        printed++;
        std::fprintf(stderr, "[PKG] slot=%d pkg=%08x blk=%08x st=%u id=%08x/%08x f20=%08x f40=%08x mgr=%08x m128=%08x m136=%08x m160=%u m164=%u m168=%u\n",
            slot, pkg, blk, st, r32(pkg + 8), r32(pkg + 12), f20, f40, mgr, m128, m136, m160, m164, m168);
        std::fflush(stderr);
        return;
    }
    if (id == 82 || id == 83) {
        static int c82 = 0, c83 = 0;
        static uint32_t lk82[8] = {}, lk83[8] = {};
        uint32_t S = a;
        if (S < 0x40000000u || S >= 0x8b000000u) return;
        uint32_t sv = r32(S);
        uint32_t s4 = r32(S + 4), s8 = r32(S + 8), s12 = r32(S + 12), s16 = r32(S + 16);
        uint32_t u = r32(S + 20);
        uint32_t c20 = u & 0xFFFFu, c26 = (u >> 16) & 0xFFFFu;
        uint32_t w = r32(S + 24);
        uint32_t c24 = w & 0xFFFFu, c32 = (w >> 16) & 0xFFFFu;
        uint32_t y = r32(S + 32);
        uint32_t c34 = (y >> 16) & 0xFFFFu;
        uint32_t bs = r32(S + 28), s40 = r32(S + 40), s44 = r32(S + 44);
        uint32_t sv44 = 0, m8 = 0, bsd = 0, bw0 = 0, bw1 = 0, bsw = 0;
        if (s44 >= 0x40000000u && s44 < 0x8b000000u) {
            sv44 = r32(s44); m8 = (sv44 >= 0x82000000u && sv44 < 0x86000000u) ? r32(sv44 + 8) : 0;
        }
        if (bs >= 0x40000000u && bs < 0x8b000000u) {
            bsw = r32(bs + 4); bsd = r32(bs + 12);
            if (bsd >= 0x40000000u && bsd < 0x90000000u) { bw0 = r32(bsd); bw1 = r32(bsd + 4); }
        }
        uint32_t vals[8] = {sv, s4 ^ s8, s12 ^ s16, u, w, bs, s44, bw0 ^ bw1};
        static uint32_t* lk = nullptr;
        int* cntp = nullptr;
        if (id == 82) { lk = lk82; cntp = &c82; } else { lk = lk83; cntp = &c83; }
        bool same = true;
        for (int i = 0; i < 8; i++) if (lk[i] != vals[i]) same = false;
        if (same && *cntp >= 3) return;
        for (int i = 0; i < 8; i++) lk[i] = vals[i];
        (*cntp)++;
        if (*cntp <= 80) {
            uint32_t t4 = (s4 >= 0x40000000u && s4 < 0x90000000u) ? r32(s4) : 0;
            uint32_t t8 = (s8 >= 0x40000000u && s8 < 0x90000000u) ? r32(s8) : 0;
            uint32_t t12 = (s12 >= 0x40000000u && s12 < 0x90000000u) ? r32(s12) : 0;
            uint32_t t16 = (s16 >= 0x40000000u && s16 < 0x90000000u) ? r32(s16) : 0;
            std::fprintf(stderr, "[R%d] call=%d S=%08x vt=%08x s4=%08x[t=%04x,%04x] s8=%08x[t=%04x,%04x] s12=%08x[t=%04x,%04x] s16=%08x[t=%04x,%04x] c20=%u c26=%u c24=%u c32=%u c34=%u bs=%08x bsw=%08x bsd=%08x bw=%08x,%08x s40=%08x s44=%08x s44vt=%08x s44m8=%08x\n",
                id, *cntp, S, sv, s4, t4 & 0xFFFFu, t4 >> 16, s8, t8 & 0xFFFFu, t8 >> 16,
                s12, t12 & 0xFFFFu, t12 >> 16, s16, t16 & 0xFFFFu, t16 >> 16,
                c20, c26, c24, c32, c34, bs, bsw, bsd, bw0, bw1, s40, s44, sv44, m8);
            std::fflush(stderr);
        }
        return;
    }
    if (id >= 84 && id <= 87) {
        uint32_t obj = a;
        if (obj != 0x842F2250u && obj != 0x842F3050u) return;
        static int c87 = 0;
        static uint32_t k87[8] = {};
        uint32_t k[8] = {(uint32_t)id, obj, b, c, d, r32(obj + 192), 0, 0};
        static uint32_t last[8] = {};
        static int distinct = 0;
        bool same = true;
        for (int i = 0; i < 8; i++) if (last[i] != k[i]) same = false;
        if (same) return;
        for (int i = 0; i < 8; i++) last[i] = k[i];
        distinct++;
        if (distinct <= 250) {
            std::fprintf(stderr, "[R%d] n=%d obj=%08x r4=%08x r5=%08x lr=%08x word0=%08x\n",
                id, distinct, obj, b, c, d, r32(obj + 192));
            std::fflush(stderr);
        }
        return;
    }
    if (id == 81) {
        static int c81 = 0;
        uint32_t bs = a, out = b;
        uint32_t b4 = 0, b8 = 0, data = 0, w0 = 0, w1 = 0;
        if (bs >= 0x40000000u && bs < 0x8b000000u) {
            b4 = r32(bs + 4); b8 = r32(bs + 8); data = r32(bs + 12);
            if (data >= 0x40000000u && data < 0x90000000u) { w0 = r32(data); w1 = r32(data + 4); }
        }
        if (c81++ < 20) {
            std::fprintf(stderr, "[BS81] call=%d bs=%08x out=%08x f4=%08x f8=%08x data=%08x w0=%08x w1=%08x\n",
                c81, bs, out, b4, b8, data, w0, w1);
            std::fflush(stderr);
        }
        // dynamic watch disabled (bitset writes are frequent per-frame)
        return;
    }
    if (id == 76) {
        static int c76 = 0; static uint32_t l76[4] = {};
        uint32_t o = a;
        if (o < 0x40000000u || o >= 0x8b000000u) return;
        uint32_t r504 = r32(o + 504);
        uint32_t r172 = (r504 >= 0x40000000u && r504 < 0x8b000000u) ? r32(r504 + 172) : 0;
        uint32_t r392 = (r172 >= 0x40000000u && r172 < 0x8b000000u) ? r32(r172 + 392) : 0;
        uint32_t f4 = r32(o + 4), f320 = r32(o + 320);
        uint32_t e0 = 0, e16 = 0;
        if (r392 != 65535 && f320 >= 0x40000000u && f320 < 0x8b000000u && r392 >= f4 && (r392 - f4) < 100000) {
            uint32_t ep = f320 + (r392 - f4) * 28u;
            e0 = r32(ep); e16 = r32(ep + 16);
        }
        c76++;
        if (c76 <= 3 || l76[0] != r392 || l76[1] != e0 || l76[2] != r172 || l76[3] != f4) {
            l76[0] = r392; l76[1] = e0; l76[2] = r172; l76[3] = f4;
            if (c76 <= 200) {
                std::fprintf(stderr, "[R76] call=%d obj=%08x 504=%08x P=%08x P392=%u f4=%08x f320=%08x e0=%08x e16=%08x\n",
                    c76, o, r504, r172, r392, f4, f320, e0, e16);
                std::fflush(stderr);
            }
        }
        return;
    }
    if (id == 77) {
        static int c77 = 0;
        if (c77++ < 120) {
            uint32_t slot = a;
            uint32_t ptr = (slot >= 0x40000000u && slot < 0x8b000000u) ? r32(slot) : 0;
            uint32_t vt = (ptr >= 0x40000000u && ptr < 0x8b000000u) ? r32(ptr) : 0;
            uint32_t m8 = (vt >= 0x82000000u && vt < 0x86000000u) ? r32(vt + 8) : 0;
            std::fprintf(stderr, "[R77] call=%d idx=%u id=%u slot=%08x ptr=%08x vt=%08x m8=%08x\n", c77, b, c, slot, ptr, vt, m8);
            std::fflush(stderr);
        }
        return;
    }
    if (id == 78) {
        static int c78 = 0;
        if (c78++ < 120) {
            std::fprintf(stderr, "[R78] call=%d r29=%u r11=%08x r8=%08x r10=%08x\n", c78, a, b, c, d);
            std::fflush(stderr);
        }
        return;
    }
    if (id == 79) {
        static int c79 = 0; static uint32_t l79o = 0, l79b = 0xffffffffu;
        uint32_t o = a, arg = b;
        if (o < 0x40000000u || o >= 0x8b000000u) return;
        if (o != l79o || arg != l79b) {
            l79o = o; l79b = arg;
            if (c79 < 80) {
                uint32_t vp = r32(o);
                uint32_t w = 0;
                uint32_t off = 192u + ((arg >> 5) * 4u);
                if (off < 220u) w = r32(o + off);
                std::fprintf(stderr, "[R79] call=%d obj=%08x arg=%u vp=%08x w=%08x bit=%u\n",
                    c79, o, arg, vp, w, (arg < 32) ? ((w >> arg) & 1u) : 0u);
                std::fflush(stderr);
            }
            c79++;
        }
        return;
    }
    if (id == 70 || id == 72 || id == 73) {
        uint32_t o = a;
        if (o < 0x40000000u || o >= 0x8b000000u) return;
        static int counts[8] = {};
        static uint32_t last[8][8] = {};
        int ci = id - 69;
        counts[ci]++;
        uint32_t f1246 = 0, f1120 = 0, f144 = 0, f372 = 0, f516 = 0, f482 = 0, b459 = 0, b483 = 0, ovt = 0;
        uint32_t vp = 0, meth = 0;
        if (id == 70) {
            f1246 = base[o + 1246]; f1120 = r32(o + 1120);
            if (f1120 >= 0x40000000u && f1120 < 0x8b000000u) {
                b459 = base[f1120 + 459];
                b483 = (f1120 >= 24u) ? base[f1120 - 24u + 483u] : 0;
                vp = r32(f1120); if (vp >= 0x82000000u && vp < 0x86000000u) meth = r32(vp);
            }
        } else if (id == 72) {
            f144 = r32(o + 144); f372 = r32(o + 372);
            if (f144 >= 0x40000000u && f144 < 0x8b000000u) { vp = r32(f144); if (vp >= 0x82000000u && vp < 0x86000000u) meth = r32(vp + 192); }
            static uint32_t l72b[28] = {};
            uint32_t ivt = r32(o);
            uint32_t out = (o >= 0x20u) ? (o - 32u) : 0;
            uint32_t ovt = r32(out);
            uint32_t f404 = r32(out + 404), f420 = r32(out + 420), f424 = r32(out + 424), f120 = r32(out + 120);
            uint32_t f132 = r32(out + 132), f136 = r32(out + 136), f408 = r32(out + 408), f412 = r32(out + 412), f416 = r32(out + 416);
            uint32_t f640 = r32(out + 640), f644 = r32(out + 644), p392 = r32(o + 392);
            uint32_t f124 = r32(out + 124), f140 = r32(out + 140), f700 = r32(out + 700);
            uint32_t bs4 = 0, bs8 = 0, bsd = 0, bw0 = 0, bw1 = 0;
            if (f644 >= 0x40000000u && f644 < 0x8b000000u) {
                bs4 = r32(f644 + 4); bs8 = r32(f644 + 8); bsd = r32(f644 + 12);
                if (bsd >= 0x40000000u && bsd < 0x90000000u) { bw0 = r32(bsd); bw1 = r32(bsd + 4); }
            }
            uint32_t f88 = r32(o + 88), f76 = (f88 >= 0x40000000u && f88 < 0x8b000000u) ? r32(f88 + 76) : 0;
            uint32_t vp76 = (f76 >= 0x40000000u && f76 < 0x8b000000u) ? r32(f76) : 0;
            uint32_t me104 = (vp76 >= 0x82000000u && vp76 < 0x86000000u) ? r32(vp76 + 104) : 0;
            uint32_t q4 = (f76 >= 0x40000000u && f76 < 0x8b000000u) ? r32(f76 + 4) : 0;
            uint32_t q320 = (f76 >= 0x40000000u && f76 < 0x8b000000u) ? r32(f76 + 320) : 0;
            uint32_t t0 = (f132 >= 0x40000000u && f132 < 0x8b000000u) ? r32(f132) : 0;
            uint32_t t1 = (f132 >= 0x40000000u && f132 < 0x8b000000u) ? r32(f132 + 4) : 0;
            uint32_t k2[28] = {f88, f76, vp76, me104, ivt, ovt, f404, f420, f424, f120, f132, f136, f408, f412, f416, f640, f644, p392, q4, q320, t0, t1, f124, f140, f700, bs4 ^ bw0, bw1, bsd};
            bool same2 = true; for (int i = 0; i < 28; i++) if (l72b[i] != k2[i]) same2 = false;
            if (!same2) {
                for (int i = 0; i < 28; i++) l72b[i] = k2[i];
                static int n72x = 0;
                if (n72x++ < 80) {
                    std::fprintf(stderr, "[R72x] obj=%08x ivt=%08x out=%08x ovt=%08x f404=%08x f420=%u f424=%u p392=%u f88=%08x f76=%08x vp76=%08x me104=%08x f120=%08x f132=%08x[t0=%08x t1=%08x] f136=%08x f408=%u f412=%u f416=%u f640=%08x f644=%08x Q4=%08x Q320=%08x f124=%08x f140=%08x f700=%08x bs4=%08x bs8=%08x bsd=%08x bw0=%08x bw1=%08x\n",
                        o, ivt, out, ovt, f404, f420, f424, p392, f88, f76, vp76, me104, f120, f132, t0, t1, f136, f408, f412, f416, f640, f644, q4, q320, f124, f140, f700, bs4, bs8, bsd, bw0, bw1);
                    std::fflush(stderr);
                    uint32_t s156 = r32(out + 156);
                    uint32_t sv = 0, s4 = 0, s8 = 0, s12 = 0, s16 = 0, s40 = 0, s44 = 0;
                    uint32_t s20 = 0, s26 = 0, s28 = 0, s24 = 0;
                    uint32_t a12_0 = 0, a12_1 = 0, a16_0 = 0, a16_1 = 0, a4_0 = 0, a8_0 = 0;
                    uint32_t sv40 = 0, sv44 = 0, sv44m8 = 0;
                    if (s156 >= 0x40000000u && s156 < 0x8b000000u) {
                        sv = r32(s156);
                        s4 = r32(s156 + 4); s8 = r32(s156 + 8); s12 = r32(s156 + 12); s16 = r32(s156 + 16);
                        uint32_t u = r32(s156 + 20);
                        s20 = u & 0xFFFFu; s26 = (u >> 16) & 0xFFFFu;
                        uint32_t w = r32(s156 + 24);
                        s24 = w & 0xFFFFu; uint32_t s32 = (w >> 16) & 0xFFFFu;
                        uint32_t x = r32(s156 + 28);
                        s28 = x;
                        uint32_t y = r32(s156 + 32);
                        uint32_t s34 = (y >> 16) & 0xFFFFu;
                        s40 = r32(s156 + 40); s44 = r32(s156 + 44);
                        if (s12 >= 0x40000000u && s12 < 0x90000000u) {
                            uint32_t q = r32(s12); a12_0 = q & 0xFFFFu; a12_1 = (q >> 16) & 0xFFFFu;
                        }
                        if (s16 >= 0x40000000u && s16 < 0x90000000u) {
                            uint32_t q = r32(s16); a16_0 = q & 0xFFFFu; a16_1 = (q >> 16) & 0xFFFFu;
                        }
                        if (s4 >= 0x40000000u && s4 < 0x90000000u) a4_0 = r32(s4) & 0xFFFFu;
                        if (s8 >= 0x40000000u && s8 < 0x90000000u) a8_0 = r32(s8) & 0xFFFFu;
                        if (s40 >= 0x40000000u && s40 < 0x8b000000u) sv40 = r32(s40);
                        if (s44 >= 0x40000000u && s44 < 0x8b000000u) { sv44 = r32(s44); sv44m8 = r32(sv44 + 8); }
                        std::fprintf(stderr, "[R72s] S=%08x vt=%08x s4=%08x s8=%08x s12=%08x s16=%08x c20=%u c26=%u c24=%u c32=%u c34=%u bs=%08x s40=%08x s44=%08x A12=%u,%u A16=%u,%u A4_0=%u A8_0=%u s40vt=%08x s44vt=%08x s44m8=%08x\n",
                            s156, sv, s4, s8, s12, s16, s20, s26, s24, s32, s34, s28, s40, s44, a12_0, a12_1, a16_0, a16_1, a4_0, a8_0, sv40, sv44, sv44m8);
                        std::fflush(stderr);
                    }
                }
            }
        } else {
            ovt = r32(o); f516 = r32(o + 516); f482 = base[o + 482]; b483 = base[o + 483];
            if (f516 >= 0x40000000u && f516 < 0x8b000000u) { vp = r32(f516); if (vp >= 0x82000000u && vp < 0x86000000u) meth = r32(vp + 136); }
        }
        uint32_t key[8] = {o, f1246, f1120, f144 ^ f372, f516, f482 ^ b483, b459 ^ ovt, vp ^ meth};
        bool same = true;
        for (int i = 0; i < 8; i++) if (last[ci][i] != key[i]) { same = false; break; }
        if (!same || counts[ci] <= 3 || (counts[ci] % 1000) == 0) {
            for (int i = 0; i < 8; i++) last[ci][i] = key[i];
            if (counts[ci] <= 200 || (counts[ci] % 1000) == 0) {
                std::fprintf(stderr, "[R%d] call=%d obj=%08x ovt=%08x 1246=%02x 1120=%08x 144=%08x 372=%08x 516=%08x 482=%02x 483=%02x b459=%02x vp=%08x meth=%08x\n",
                    id, counts[ci], o, ovt, f1246, f1120, f144, f372, f516, f482, b483, b459, vp, meth);
                std::fflush(stderr);
            }
        }
        return;
    }
    if (id == 74) {
        static int c74 = 0; static uint32_t l74a = 0xffffffffu;
        if (b == 2u) {
            c74++;
            if (c74 <= 3 || a != l74a) {
                l74a = a;
                if (c74 <= 120) {
                    uint32_t a0 = r32(0x842F2240u), a1 = r32(0x842F2244u);
                    uint32_t obj = 0, w = 0;
                    if (a1 < 16u) obj = 0x842F2250u + (a0 * 16u + a1) * 224u;
                    else obj = 0x842F2250u + a0 * 3584u;
                    uint32_t off = 192u + ((b >> 5) * 4u);
                    if (obj >= 0x842F2250u && obj < 0x842F2250u + 0x4000u && off < 220u) w = r32(obj + off);
                    std::fprintf(stderr, "[R74] call=%d ret=%08x arg=%u a0=%u a1=%u obj=%08x w=%08x bit=%u\n",
                        c74, a, b, a0, a1, obj, w, (w >> (b & 31)) & 1u);
                    std::fflush(stderr);
                }
            }
        }
        return;
    }
    if (id == 75) {
        static int c75 = 0; static uint32_t lm0 = 0xffffffffu, lm1 = 0xffffffffu;
        c75++;
        if (c75 <= 3 || c != lm0 || a != lm1) {
            lm0 = c; lm1 = a;
            if (c75 <= 120) {
                std::fprintf(stderr, "[R75] call=%d ret=%u marker=%u r31=%08x\n", c75, a, c, b);
                std::fflush(stderr);
            }
        }
        return;
    }
    if (id == 69) {
        uint32_t ctl = r32(0x842F6CC8u);
        static uint32_t last[16] = {}; static int n69 = 0;
        uint32_t key[8] = {ctl, 0, 0, 0, 0, 0, 0, 0};
        if (ctl >= 0x40000000u && ctl < 0x8b000000u) {
            key[1] = r32(ctl + 32); key[2] = r32(ctl + 72); key[3] = r32(ctl + 76);
            key[4] = r32(ctl + 80); key[5] = r32(ctl + 84); key[6] = r32(ctl + 88); key[7] = r32(ctl + 92);
        }
        bool same = true;
        for (int i = 0; i < 8; i++) if (last[i] != key[i]) { same = false; break; }
        if (same) return;
        for (int i = 0; i < 8; i++) last[i] = key[i];
        if (n69++ > 40) return;
        uint32_t vp = (ctl >= 0x40000000u && ctl < 0x8b000000u) ? r32(ctl + 32) : 0;
        uint32_t meth = (vp >= 0x82000000u && vp < 0x86000000u) ? r32(vp + 40) : 0;
        std::fprintf(stderr, "[CYP] call=%d ctl=%08x vp32=%08x meth40=%08x f72=%08x f76=%08x f80=%08x f84=%08x", n69, ctl, vp, meth, key[2], key[3], key[4], key[5]);
        if (ctl >= 0x40000000u && ctl < 0x8b000000u) {
            for (int o = 0; o <= 0x60; o += 4) std::fprintf(stderr, " +%02x=%08x", o, r32(ctl + o));
        }
        std::fprintf(stderr, "\n");
        std::fflush(stderr);
        return;
    }
    if (id >= 66 && id <= 68) {
        static int mcnt = 0;
        if (mcnt++ < 300) {
            std::fprintf(stderr, "[M%d] obj=%08x arg=%08x lr=%08x\n", id, a, b, c);
            std::fflush(stderr);
        }
        return;
    }
    if (id == 65) {
        uint32_t blk = a;
        if (blk < 0x40000000u || blk >= 0x8b000000u) return;
        uint32_t grp = r32(blk + 92);
        int slot = -1;
        uint32_t scnt = r32(0x8429EED0u);
        if (scnt > 32) scnt = 32;
        for (uint32_t i = 0; i < scnt; i++) {
            uint32_t sb = r32(0x8429EEB0u + 4u * i);
            if (sb >= 0x40000000u && sb < 0x8b000000u && r32(sb + 36) == grp) { slot = (int)i; break; }
        }
        if (slot != 0) return;
        uint32_t sp = r32(blk + 104);
        if (sp < 3) return;
        static int cnt65 = 0;
        if (cnt65++ >= 150) return;
        uint32_t r13 = c;
        uint32_t t0 = r32(r13 + 0);
        uint32_t jc = t0 ? r32(t0 + 32) : 0;
        uint64_t dl = (jc >= 0x40000000u && jc < 0x8b000000u) ? (((uint64_t)r32(jc + 16) << 32) | r32(jc + 20)) : 0;
        uint64_t now = __rdtsc();
        uint32_t pn = r32(blk + 264), pa = r32(blk + 112);
        uint32_t p0 = (pa >= 0x40000000u && pa < 0x8b000000u && pn > 0) ? r32(pa) : 0;
        uint32_t pst = p0 ? r32(p0 + 32) : 0;
        uint32_t mg = p0 ? r32(p0 + 208) : 0;
        uint32_t m128 = mg ? r32(mg + 128) : 0, m136 = mg ? r32(mg + 136) : 0, m160 = mg ? r32(mg + 160) : 0, m164 = mg ? r32(mg + 164) : 0, m168 = mg ? r32(mg + 168) : 0;
        std::fprintf(stderr, "[C65] #%d blk=%08x sp=%u jc=%08x dl=%llx now=%llx diff=%lld pst=%u m128=%08x m136=%08x m160=%u m164=%u m168=%u\n",
            cnt65, blk, sp, jc, (unsigned long long)dl, (unsigned long long)now, (long long)(dl - now), pst, m128, m136, m160, m164, m168);
        std::fflush(stderr);
        return;
    }
    if (id == 63) {
        uint32_t wr = a;
        if (wr < 0x40000000u || wr >= 0x8b000000u) return;
        uint32_t blk = r32(wr + 40);
        if (blk < 0x40000000u || blk >= 0x8b000000u) return;
        uint32_t grp = r32(blk + 92);
        int slot = -1;
        uint32_t scnt = r32(0x8429EED0u);
        if (scnt > 32) scnt = 32;
        for (uint32_t i = 0; i < scnt; i++) {
            uint32_t sb = r32(0x8429EEB0u + 4u * i);
            if (sb >= 0x40000000u && sb < 0x8b000000u && r32(sb + 36) == grp) { slot = (int)i; break; }
        }
        if (slot != 0) return;
        static uint32_t lstep = 0xffffffffu; static int cnt = 0;
        uint32_t sp = r32(blk + 104);
        if (cnt < 260) {
            cnt++;
            std::fprintf(stderr, "[W63] #%d blk=%08x st=%u sp=%u fl=%02x\n", cnt, blk, r32(blk + 100), sp, base[blk + 280]);
            std::fflush(stderr);
        }
        (void)lstep;
        return;
    }
    if (id >= 56 && id <= 61) {
        uint32_t blk = a;
        if (blk < 0x40000000u || blk >= 0x8b000000u) return;
        uint32_t st = r32(blk + 100), sp = r32(blk + 104), grp = r32(blk + 92);
        uint32_t fl = base[blk + 280];
        int slot = -1;
        uint32_t scnt = r32(0x8429EED0u);
        if (scnt > 32) scnt = 32;
        for (uint32_t i = 0; i < scnt; i++) {
            uint32_t sb = r32(0x8429EEB0u + 4u * i);
            if (sb >= 0x40000000u && sb < 0x8b000000u && r32(sb + 36) == grp) { slot = (int)i; break; }
        }
        if (slot < 0) return;
        uint32_t hlp = (grp >= 0x40000000u && grp < 0x8b000000u) ? r32(grp + 48) : 0;
        uint32_t hvt = (hlp >= 0x40000000u && hlp < 0x8b000000u) ? r32(hlp) : 0;
        static uint32_t lk[64] = {}; static uint32_t ls[64] = {}, lp[64] = {}, lf[64] = {};
        static int nl = 0, printed = 0;
        int k = -1;
        if (id == 56) {
            for (int i = 0; i < nl; i++) if (lk[i] == blk) { k = i; break; }
            if (k < 0 && nl < 64) { k = nl++; lk[k] = blk; ls[k] = 0xffffffffu; lp[k] = 0xffffffffu; lf[k] = 0xffffffffu; }
            if (k >= 0) {
                if (ls[k] == st && lp[k] == sp && lf[k] == fl) return;
                ls[k] = st; lp[k] = sp; lf[k] = fl;
            }
            if (printed >= 200) return;
            printed++;
        } else {
            static int cnt57[8] = {};
            if (cnt57[id - 54]++ >= 120) return;
        }
        std::fprintf(stderr, "[BLKs%d] slot=%d blk=%08x st=%u step=%u fl=%02x grp=%08x hlp=%08x hvt=%08x b=%08x c=%08x\n", id, slot, blk, st, sp, fl, grp, hlp, hvt, b, c);
        if (id == 56 && sp == 3) {
            static int sp3_prints = 0;
            if (sp3_prints++ < 20) {
                uint32_t n = r32(blk + 264), arr = r32(blk + 112);
                std::fprintf(stderr, "  step3 n=%u arr=%08x idx12=%u :", n, arr, r32(blk + 12));
                if (arr >= 0x40000000u && arr < 0x8b000000u && n < 16) {
                    for (uint32_t i = 0; i < n; i++) {
                        uint32_t o = r32(arr + 4u * i);
                        if (o >= 0x40000000u && o < 0x8b000000u)
                            std::fprintf(stderr, " [%u]p=%08x vt=%08x f8=%08x fc=%08x f10=%08x f14=%08x f20=%08x", i, o, r32(o), r32(o + 8), r32(o + 12), r32(o + 16), r32(o + 20), r32(o + 32));
                        else
                            std::fprintf(stderr, " [%u]p=%08x", i, o);
                    }
                }
                std::fprintf(stderr, "\n");
            }
        }
        if (id == 56 && sp == 2) {
            static int dep_prints = 0;
            if (dep_prints++ < 40) {
                uint32_t dc = r32(blk + 152), da = r32(blk + 160);
                uint32_t wc = r32(blk + 232), wa = r32(blk + 240);
                std::fprintf(stderr, "  deps cnt=%u arr=%08x waitcnt=%u waitarr=%08x :", dc, da, wc, wa);
                if (da >= 0x40000000u && da < 0x8b000000u && dc < 16) {
                    for (uint32_t i = 0; i < dc; i++) {
                        uint32_t d = r32(da + 4u * i);
                        if (d >= 0x40000000u && d < 0x8b000000u)
                            std::fprintf(stderr, " [%u]p=%08x fl=%02x st=%u sp=%u grp=%08x v276=%08x", i, d, base[d + 280], r32(d + 100), r32(d + 104), r32(d + 92), r32(d + 276));
                        else
                            std::fprintf(stderr, " [%u]p=%08x", i, d);
                    }
                }
                if (wa >= 0x40000000u && wa < 0x8b000000u && wc < 16) {
                    for (uint32_t i = 0; i < wc; i++) {
                        uint32_t w0 = r32(wa + 8u * i), w1 = r32(wa + 8u * i + 4);
                        std::fprintf(stderr, " W[%u]=%08x/%08x", i, w0, w1);
                    }
                }
                std::fprintf(stderr, "\n");
            }
        }
        std::fflush(stderr);
        return;
    }
    if (id == 55 && a >= 0x40000000u && a < 0x8b000000u) {
        uint32_t p36 = r32(a + 36);
        uint32_t cnt = p36 ? r32(p36 + 16) : 0;
        uint32_t arr = p36 ? r32(p36 + 52) : 0;
        uint32_t jst = (arr && cnt) ? r32(arr + 100) : 0xffffffffu;
        uint32_t fl = base[a + 108];
        static uint32_t objs[16] = {}, lfl[16] = {}, ljs[16] = {};
        static int nobj = 0;
        int k = -1;
        for (int i = 0; i < nobj; i++) if (objs[i] == a) { k = i; break; }
        if (k < 0 && nobj < 16) { k = nobj++; objs[k] = a; lfl[k] = 0xdeadbeefu; ljs[k] = 0xdeadbeefu; }
        if (k >= 0) {
            if (lfl[k] == fl && ljs[k] == jst) return;
            lfl[k] = fl; ljs[k] = jst;
        }
        std::fprintf(stderr, "[SB55] obj=%08x flags=%02x jstate=%u p36=%08x cnt=%u\n", a, fl, jst, p36, cnt);
        std::fflush(stderr);
        return;
    }
    if (id >= 0 && id < 64 && cnt[id]++ >= 300) return;
    std::fprintf(stderr, "[SB%d] %08x %08x %08x %08x", id, a, b, c, d);
    if (id == 4 && a >= 0x40000000u && a < 0x8b000000u) {
        std::fprintf(stderr, " | slot=%u f100=%u f108=%02x", r32(a + 96), r32(a + 100), base[a + 108]);
    } else if (id == 18 && a >= 0x40000000u && a < 0x8b000000u) {
        std::fprintf(stderr, " | f100=%u f108=%02x f109=%02x", r32(a + 100), base[a + 108], base[a + 109]);
    } else if (id == 20) {
        for (int i = 0; i < 8; i++)
            std::fprintf(stderr, " [%d]=%08x/%08x", i, r32(0x8429EE90u + 4u * i), r32(0x8429EEB0u + 4u * i));
    } else if (id == 21 && a >= 0x40000000u && a < 0x8b000000u) {
        std::fprintf(stderr, " | +8=%08x +32=%08x +36=%08x +40=%u +48=%08x +88=%08x +92=%08x +96=%08x +100=%u +104=%08x +108=%02x",
            r32(a + 8), r32(a + 32), r32(a + 36), r32(a + 40), r32(a + 48), r32(a + 88), r32(a + 92), r32(a + 96), r32(a + 100), r32(a + 104), base[a + 108]);
    } else if (id == 22 && a >= 0x40000000u && a < 0x8b000000u) {
        std::fprintf(stderr, " | f0=%08x f4=%08x f8=%08x f12=%08x f16=%02x", r32(a), r32(a + 4), r32(a + 8), r32(a + 12), base[a + 16]);
    }
    std::fprintf(stderr, "\n");
    std::fflush(stderr);
}

extern "C" float roundevenf(float x) { return (float)nearbyint((double)x); }
