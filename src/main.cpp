#include "ppc_context.h"
#include "ppc_config.h"
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <windows.h>
#include <vector>
#include <string>
#include <algorithm>
#include <chrono>
#include <thread>

extern PPC_FUNC(_xstart);

static PPCContext* g_ctx = nullptr;
static uint8_t* g_base = nullptr;
static const uint64_t GUEST_WINDOW = 0x100000000ULL; // full 4 GB guest address space
static const char* sym_for(uint64_t rip);
extern void hle_dump(); // defined in src/hle_stubs.cpp
extern unsigned hle_total();
extern void hle_dump_threads();
extern const char* hle_last_name();
extern void hle_ring_hist();
extern int hle_host_tids(uint32_t* out, int cap);
extern void hle_diag_counts();
extern void hle_attach_main_thread(PPCContext& ctx, uint8_t* base);
extern void hle_patch_imports(uint8_t* base);
extern PPCContext* hle_current_context();

// One-shot hardware watchpoint on a guest address (used to find the writer of a
// global). Armed by the watchdog thread on the suspended main thread (DR0/DR7).
static uint64_t g_watch_hosts[4] = {};
static volatile uint32_t g_watch_guest[4] = {};
static volatile uint32_t g_dyn_watch_guest = 0;
static volatile uint32_t g_dyn_watch_armed = 0;
static HANDLE g_main_thread_handle = nullptr;
static volatile bool g_watch_hit = false;

extern "C" void hle_watch_dynamic(uint32_t guest_addr) { g_dyn_watch_guest = guest_addr; }

// Lazily commit guest pages: the whole 4 GB window is only *reserved* (no commit
// charge), and any access inside it commits just that 4 KB page on demand.
static LONG CALLBACK vectored(EXCEPTION_POINTERS* ep) {
    // Data watchpoint hit: report who wrote the watched guest word.
    if (ep->ExceptionRecord->ExceptionCode == EXCEPTION_SINGLE_STEP) {
        CONTEXT* c = ep->ContextRecord;
        uint32_t hm = c->Dr6 & 0xFu;
        if (hm == 0) return EXCEPTION_CONTINUE_EXECUTION; // not ours, ignore
        c->Dr6 = 0;
        static int hits = 0;
        for (int wi = 0; wi < 4; wi++) {
            if ((hm & (1u << wi)) == 0) continue;
            uint64_t host = g_watch_hosts[wi];
            if (!host) continue;
            if (hits < 1200) {
                hits++;
                PPCContext* hc = hle_current_context();
                const uint8_t* wq = (const uint8_t*)(uintptr_t)host;
                uint32_t wv = ((uint32_t)wq[0]<<24)|((uint32_t)wq[1]<<16)|((uint32_t)wq[2]<<8)|wq[3];
                static uint64_t lastkey[4] = {};
                uint64_t key = ((uint64_t)c->Rip << 32) ^ wv;
                if (key != lastkey[wi]) {
                    lastkey[wi] = key;
                    std::fprintf(stderr, "[WATCH%d] write guest 0x%X val=%08X rip=0x%llx %s hle_lr=0x%llx r3=0x%llx\n",
                        wi,
                        (unsigned)(host - (uint64_t)(uintptr_t)g_base),
                        wv,
                        (unsigned long long)c->Rip, sym_for(c->Rip),
                        hc ? (unsigned long long)hc->lr : 0ULL,
                        hc ? (unsigned long long)hc->r3.u64 : 0ULL);
                    std::fflush(stderr);
                }
            }
        }
        g_watch_hit = true;
        return EXCEPTION_CONTINUE_EXECUTION;
    }
    if (ep->ExceptionRecord->ExceptionCode == EXCEPTION_ACCESS_VIOLATION &&
        ep->ExceptionRecord->NumberParameters >= 2 && g_base) {
        uint64_t fault = ep->ExceptionRecord->ExceptionInformation[1];
        uint64_t b = (uint64_t)(uintptr_t)g_base;
        if (fault >= b && fault < b + GUEST_WINDOW) {
            uint64_t page = fault & ~0xFFFULL;
            if (VirtualAlloc((void*)page, 0x1000, MEM_COMMIT, PAGE_READWRITE))
                return EXCEPTION_CONTINUE_EXECUTION;
        }
    }
    return EXCEPTION_CONTINUE_SEARCH;
}

static LONG WINAPI handler(EXCEPTION_POINTERS* ep) {
    PPCContext* hc = hle_current_context();
    if (hc) g_ctx = hc;
    std::fprintf(stderr, "CRASH: code=0x%08X addr=0x%p rip=0x%llx lr=0x%llx r1=0x%llx r3=0x%llx r4=0x%llx r5=0x%llx\n",
        ep->ExceptionRecord->ExceptionCode,
        ep->ExceptionRecord->ExceptionAddress,
        (unsigned long long)ep->ContextRecord->Rip,
        g_ctx ? (unsigned long long)g_ctx->lr : 0ULL,
        g_ctx ? (unsigned long long)g_ctx->r1.u64 : 0ULL,
        g_ctx ? (unsigned long long)g_ctx->r3.u64 : 0ULL,
        g_ctx ? (unsigned long long)g_ctx->r4.u64 : 0ULL,
        g_ctx ? (unsigned long long)g_ctx->r5.u64 : 0ULL);
    if (g_ctx) {
        std::fprintf(stderr, "REGS: r0=0x%llx ctr=0x%llx r10=0x%llx r11=0x%llx r30=0x%llx r31=0x%llx r29=0x%llx\n",
            (unsigned long long)g_ctx->r0.u64, (unsigned long long)g_ctx->ctr.u64,
            (unsigned long long)g_ctx->r10.u64,
            (unsigned long long)g_ctx->r11.u64,
            (unsigned long long)g_ctx->r30.u64,
            (unsigned long long)g_ctx->r31.u64,
            (unsigned long long)g_ctx->r29.u64);
        std::fprintf(stderr, "REGS2: r12=0x%llx r24=0x%llx r25=0x%llx r26=0x%llx r27=0x%llx r28=0x%llx r6=0x%llx r7=0x%llx r8=0x%llx r9=0x%llx\n",
            (unsigned long long)g_ctx->r12.u64,
            (unsigned long long)g_ctx->r24.u64,
            (unsigned long long)g_ctx->r25.u64,
            (unsigned long long)g_ctx->r26.u64,
            (unsigned long long)g_ctx->r27.u64,
            (unsigned long long)g_ctx->r28.u64,
            (unsigned long long)g_ctx->r6.u64,
            (unsigned long long)g_ctx->r7.u64,
            (unsigned long long)g_ctx->r8.u64,
            (unsigned long long)g_ctx->r9.u64);
        if (g_base) {
            auto ld32 = [](const uint8_t* p) -> uint32_t {
                return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3];
            };
            uint32_t mgr = ld32(g_base + 0x842992A0u);
            uint32_t aux = ld32(g_base + 0x842992A4u);
            uint32_t mgr_L = (mgr >= 0x10000u) ? ld32(g_base + mgr + 4u) : 0;
            uint32_t aux_f = (aux >= 0x10000u) ? ld32(g_base + aux) : 0;
            std::fprintf(stderr, "GLOBALS: mgr=0x%08x aux=0x%08x mgr_L=0x%08x aux0=0x%08x\n",
                mgr, aux, mgr_L, aux_f);
            auto pr = [&](const char* nm, uint32_t off) {
                uint32_t hi = ld32(g_base + g_ctx->r1.u32 + off);
                uint32_t lo = ld32(g_base + g_ctx->r1.u32 + off + 4);
                std::fprintf(stderr, " %s=+%x:%08x:%08x", nm, off, hi, lo);
            };
            std::fprintf(stderr, "SAVED:");
            pr("c3a90_r29", 0x380); pr("c3a90_r30", 0x388); pr("c3a90_r31", 0x390);
            pr("c9f670_r31", 0xf0);
            pr("c9f708_r31", 0x1e0);
            pr("vm_r29", 0x4c0); pr("vm_r30", 0x4c8); pr("vm_r31", 0x4d0);
            pr("c94498_r29", 0x530); pr("c94498_r30", 0x538); pr("c94498_r31", 0x540);
            std::fprintf(stderr, "\n");
            uint32_t sp0 = g_ctx->r1.u32;
            auto scan = [&](uint32_t val) {
                std::fprintf(stderr, " SCAN(%08x):", val);
                for (uint32_t off = 0; off < 0x1800; off += 4) {
                    if (ld32(g_base + sp0 + off) == val)
                        std::fprintf(stderr, " +%x", off);
                }
            };
            scan(mgr_L);
            scan(0x83CA4B24u); scan(0x83CA2A74u); scan(0x83CA2FC0u);
            scan(0x83CA3B2Cu); scan(0x83C9F730u); scan(0x83C9F6B4u);
            scan(0x83C94520u); scan(0x83C92760u); scan(0x83C94734u);
            scan(0x83CA4B1Cu);
            std::fprintf(stderr, "\n");
            {
                uint32_t spb = g_ctx->r1.u32;
                for (uint32_t off = 0; off < 0x700; off += 0x20) {
                    std::fprintf(stderr, "STK +%03x:", off);
                    for (uint32_t j = 0; j < 0x20; j += 4)
                        std::fprintf(stderr, " %08x", ld32(g_base + spb + off + j));
                    std::fprintf(stderr, "\n");
                }
                if (mgr_L >= 0x10000u) {
                    for (uint32_t off = 0; off < 0x100; off += 0x20) {
                        std::fprintf(stderr, "L   +%03x:", off);
                        for (uint32_t j = 0; j < 0x20; j += 4)
                            std::fprintf(stderr, " %08x", ld32(g_base + mgr_L + off + j));
                        std::fprintf(stderr, "\n");
                    }
                    uint32_t spc = ld32(g_base + mgr_L + 0x18);
                    if (spc >= 0x40000u && spc < 0xFFF00000u) {
                        for (int32_t off = -0x40; off < 0x80; off += 0x20) {
                            std::fprintf(stderr, "CODE %08x:", spc + (uint32_t)off);
                            for (uint32_t j = 0; j < 0x20; j += 4)
                                std::fprintf(stderr, " %08x", ld32(g_base + spc + off + j));
                            std::fprintf(stderr, "\n");
                        }
                    }
                }
            }
            uint32_t sp = g_ctx->r1.u32;
            std::fprintf(stderr, "GSTACK:");
            int printed = 0;
            for (uint32_t off = 0; off < 0x1200 && printed < 48; off += 4) {
                uint8_t* p = g_base + sp + off;
                uint32_t v = ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3];
                if (v >= 0x82260000u && v < 0x84440000u) {
                    std::fprintf(stderr, " +%x:%08x", off, v);
                    printed++;
                }
            }
            std::fprintf(stderr, "\n");
            std::fflush(stderr);
        }
    }
    hle_dump();
    // real faulting address (ExceptionInformation[1]) for access violations
    if (ep->ExceptionRecord->ExceptionCode == EXCEPTION_ACCESS_VIOLATION &&
        ep->ExceptionRecord->NumberParameters >= 2) {
        uint64_t fault = ep->ExceptionRecord->ExceptionInformation[1];
        const char* rw = ep->ExceptionRecord->ExceptionInformation[0] ? "write" : "read";
        std::fprintf(stderr, "FAULT: addr=0x%llx %s", (unsigned long long)fault, rw);
        if (g_base) {
            auto ld32b = [](const uint8_t* p) -> uint32_t {
                return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3];
            };
            uint32_t g1 = ld32b(g_base + 0x820008FCu);
            uint32_t vt = (g1 >= 0x10000u && g1 < 0xFFFF0000u) ? ld32b(g_base + g1) : 0;
            uint32_t fn = (vt >= 0x10000u && vt < 0xFFFF0000u) ? ld32b(g_base + vt + 24u) : 0;
            std::fprintf(stderr, "DIAG: [820008FC]=%08x [g1]=%08x [vt+24]=%08x\n", g1, vt, fn);
            uint32_t r13g = g_ctx->r13.u32;
            uint32_t tlsb = (r13g >= 0x10000u && r13g < 0xFFFF0000u) ? ld32b(g_base + r13g) : 0;
            uint32_t tv16 = (tlsb >= 0x10000u && tlsb < 0xFFFF0000u) ? ld32b(g_base + tlsb + 16u) : 0;
            std::fprintf(stderr, "DIAG TLS: r13=%08x [r13]=%08x [tlsb+16]=%08x tlsb_words:", r13g, tlsb, tv16);
            if (tlsb >= 0x10000u && tlsb < 0xFFFF0000u)
                for (int k = 0; k < 24; k++) std::fprintf(stderr, " %08x", ld32b(g_base + tlsb + k * 4));
            std::fprintf(stderr, "\n");
            if (g1 >= 0x10000u && g1 < 0xFFFF0000u) {
                std::fprintf(stderr, "DIAG g1 mem:");
                for (int k = 0; k < 8; k++) std::fprintf(stderr, " %08x", ld32b(g_base + g1 + k * 4));
                std::fprintf(stderr, "\n");
            }
            if (vt >= 0x10000u && vt < 0xFFFF0000u) {
                std::fprintf(stderr, "DIAG vt mem:");
                for (int k = 0; k < 12; k++) std::fprintf(stderr, " %08x", ld32b(g_base + vt + k * 4));
                std::fprintf(stderr, "\n");
            }
            auto pr = [&](const char* nm, uint32_t off) {
                uint32_t lo = ld32b(g_base + g_ctx->r1.u32 + off);
                std::fprintf(stderr, " %s=+%x:%08x", nm, off, lo);
            };
            (void)pr;
        }
        std::fprintf(stderr, "FAULT: addr=0x%llx %s", (unsigned long long)fault, rw);
        std::fprintf(stderr, "  sym=%s\n", sym_for((uint64_t)(uintptr_t)ep->ExceptionRecord->ExceptionAddress));
    }
    std::fflush(stderr);
    // dump host stack return addresses
    uint64_t* sp = (uint64_t*)ep->ContextRecord->Rsp;
    std::fprintf(stderr, "STACK:");
    for (int i = 0; i < 16; i++) {
        std::fprintf(stderr, " %llx", (unsigned long long)sp[i]);
    }
    std::fprintf(stderr, "\n");
    {
        uint64_t* hsp = (uint64_t*)ep->ContextRecord->Rsp;
        std::fprintf(stderr, "HSCAN:");
        int shown = 0;
        for (int i = 0; i < 2048 && shown < 60; i++) {
            uint64_t v = hsp[i];
            if (v >= 0x140001000ULL && v < 0x160000000ULL) {
                std::fprintf(stderr, "\n  +%03x 0x%llx %s", i * 8, (unsigned long long)v, sym_for(v));
                shown++;
            }
        }
        std::fprintf(stderr, "\n");
    }
    std::fflush(stderr);
    return EXCEPTION_EXECUTE_HANDLER;
}

struct MapSym { uint64_t addr; std::string name; };
static std::vector<MapSym> g_syms;

static void load_map(const char* path) {
    std::ifstream m(path);
    if (!m) { std::fprintf(stderr, "map not found: %s\n", path); return; }
    std::string line;
    while (std::getline(m, line)) {
        // format: 0001:XXXXXXXX  name  0000000140001000   obj
        if (line.size() < 40) continue;
        if (line.find("0001:") == std::string::npos) continue;
        unsigned off; unsigned long long addr; char name[512];
        if (std::sscanf(line.c_str(), " %*d:%8x %511s %llx", &off, name, &addr) == 3) {
            g_syms.push_back({(uint64_t)addr, name});
        }
    }
    std::sort(g_syms.begin(), g_syms.end(), [](const MapSym&a,const MapSym&b){return a.addr<b.addr;});
    std::fprintf(stdout, "map symbols: %zu\n", g_syms.size());
}

static const char* sym_for(uint64_t rip) {
    if (g_syms.empty()) return "?";
    auto it = std::upper_bound(g_syms.begin(), g_syms.end(), rip,
        [](uint64_t v, const MapSym& s){ return v < s.addr; });
    if (it == g_syms.begin()) return "?";
    --it;
    return it->name.c_str();
}

static DWORD g_main_tid = 0;
static volatile bool g_stop = false;

static DWORD WINAPI dynwatch(LPVOID) {
    for (;;) {
        Sleep(2);
        uint32_t want = g_dyn_watch_guest;
        if (!want || want == g_dyn_watch_armed || !g_main_thread_handle) continue;
        if (SuspendThread(g_main_thread_handle) == (DWORD)-1) continue;
        CONTEXT wc{};
        wc.ContextFlags = CONTEXT_DEBUG_REGISTERS;
        if (GetThreadContext(g_main_thread_handle, &wc)) {
            g_watch_hosts[3] = (uint64_t)(uintptr_t)(g_base + want);
            g_watch_guest[3] = want;
            wc.Dr0 = g_watch_hosts[0]; wc.Dr1 = g_watch_hosts[1];
            wc.Dr2 = g_watch_hosts[2]; wc.Dr3 = g_watch_hosts[3];
            uint32_t dr7 = 0;
            for (int i = 0; i < 4; i++) if (g_watch_hosts[i]) {
                dr7 |= (1u << (2 * i));
                dr7 |= (1u << (16 + 4 * i));
                dr7 |= (3u << (18 + 4 * i));
            }
            wc.Dr7 = dr7;
            if (SetThreadContext(g_main_thread_handle, &wc)) {
                g_dyn_watch_armed = want;
                std::fprintf(stderr, "[WATCH] dyn armed guest 0x%X (slot3)\n", want);
                std::fflush(stderr);
            }
        }
        ResumeThread(g_main_thread_handle);
    }
}

static DWORD WINAPI watchdog(LPVOID) {
    std::fprintf(stderr, "[wd] enter tid=%lu main=%lu\n", GetCurrentThreadId(), g_main_tid);
    std::fflush(stderr);
    for (int i = 0; i < 300 && !g_stop; i++) {
        Sleep(i < 6 ? 250 : 1000);
        {
            static int tchk = 0;
            if (i >= 6 && (tchk++ % 3) == 0) {
                auto t0 = std::chrono::steady_clock::now(); Sleep(1);
                double a = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
                t0 = std::chrono::steady_clock::now();
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
                double b = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
                std::fprintf(stderr, "[TCHK %d] Sleep(1)=%.2fms sleep_for=%.2fms\n", i, a, b);
                std::fflush(stderr);
            }
        }
        if (!g_base) continue;
        auto rd32 = [](const uint8_t* p) -> uint32_t {
            return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3];
        };
        uint32_t mgr = 0x40188000u;
        uint32_t c1 = rd32(g_base + 0x82000954u);
        uint32_t cv = c1 ? rd32(g_base + c1) : 0;
        uint32_t wptr = rd32(g_base + 0x7FC80000u + 0x714u);
        if (rd32(g_base + mgr) == 0x82189c40u) {
            uint32_t grp = rd32(g_base + 0x842ABB30u);
            uint32_t grfl = (grp >= 0x40000000u && grp < 0x60000000u) ? g_base[grp + 53724u] : 0xFFu;
            uint32_t grren = (grp >= 0x40000000u && grp < 0x60000000u) ? rd32(g_base + grp + 53816u) : 0u;
            {
                uint32_t sc = rd32(g_base + 0x8429EED0u);
                if (sc > 8) sc = 8;
                std::fprintf(stderr, "[SBS] cnt=%u", sc);
                for (uint32_t si = 0; si < sc; si++) {
                    uint32_t sb = rd32(g_base + 0x8429EEB0u + 4u * si);
                    if (sb < 0x40000000u || sb >= 0x8b000000u) { std::fprintf(stderr, " s%u=%08x", si, sb); continue; }
                    uint32_t cont = rd32(g_base + sb + 36);
                    uint32_t bst = 0, bsp = 0, bfl = 0;
                    if (cont >= 0x40000000u && cont < 0x8b000000u) {
                        uint32_t cnt = rd32(g_base + cont + 16);
                        uint32_t arr = rd32(g_base + cont + 52);
                        if (cnt > 0 && arr >= 0x40000000u && arr < 0x8b000000u) {
                            bst = rd32(g_base + arr + 100); bsp = rd32(g_base + arr + 104); bfl = g_base[arr + 280];
                        }
                    }
                    std::fprintf(stderr, " s%u=%08x f=%02x bst=%u bsp=%u bfl=%02x", si, sb, g_base[sb + 108], bst, bsp, bfl);
                    if (cont >= 0x40000000u && cont < 0x8b000000u) {
                        uint32_t cnt = rd32(g_base + cont + 16);
                        uint32_t arr = rd32(g_base + cont + 52);
                        if (cnt > 0 && arr >= 0x40000000u && arr < 0x8b000000u) {
                            uint32_t pn = rd32(g_base + arr + 264), pa = rd32(g_base + arr + 112);
                            std::fprintf(stderr, " pkadd=%u/%08x", pn, pa);
                            if (pa >= 0x40000000u && pa < 0x8b000000u && pn > 0 && pn < 8) {
                                for (uint32_t pi = 0; pi < pn; pi++) {
                                    uint32_t pk = rd32(g_base + pa + 4u * pi);
                                    if (pk >= 0x40000000u && pk < 0x8b000000u) {
                                        uint32_t mg = rd32(g_base + pk + 208);
                                        uint32_t m136 = (mg >= 0x40000000u && mg < 0x8b000000u) ? rd32(g_base + mg + 136) : 0;
                                        uint32_t rq = (mg >= 0x40000000u && mg < 0x8b000000u) ? rd32(g_base + mg + 136) : 0;
                                        uint32_t rqvt = (rq >= 0x40000000u && rq < 0x8b000000u) ? rd32(g_base + rq) : 0;
                                        uint32_t rq40 = (rq >= 0x40000000u && rq < 0x8b000000u) ? rd32(g_base + rq + 40) : 0;
                                        std::fprintf(stderr, " p%u=%08x/s%u/%u/%u/%u/rq=%08x,vt=%08x,f40=%08x", pi, pk, rd32(g_base + pk + 32), m136 ? rd32(g_base + mg + 164) : rd32(g_base + mg + 168), rd32(g_base + pk + 40), rd32(g_base + pk + 20), rq, rqvt, rq40);
                                    }
                                }
                            }
                        }
                    }
                }
                std::fprintf(stderr, "\n");
                uint32_t gp = rd32(g_base + 0x84348464u);
                if (gp >= 0x40000000u && gp < 0x8b000000u) {
                    uint32_t p2 = rd32(g_base + gp + 4u);
                    uint32_t q = (p2 >= 0x40000000u && p2 < 0x8b000000u) ? rd32(g_base + p2 + 76u) : 0;
                    uint32_t m = (q >= 0x40000000u && q < 0x8b000000u) ? rd32(g_base + q + 8u) : 0;
                    std::fprintf(stderr, "[MST] gp=%08x p=%08x q=%08x m=%08x", gp, p2, q, m);
                    if (m >= 0x40000000u && m < 0x8b000000u) {
                        uint32_t f16 = (rd32(g_base + m + 16) >> 16) & 0xffff;
                        uint32_t f18 = (rd32(g_base + m + 18) >> 16) & 0xffff;
                        int chk = (f18 == 1 || f18 == 5) ? 0 : (f18 == 10010 ? (f16 == 30) : 1);
                        std::fprintf(stderr, " f16=%u f18=%u chk=%d", f16, f18, chk);
                        for (int o = 0; o < 48; o += 4) std::fprintf(stderr, " +%02x=%08x", o, rd32(g_base + m + o));
                    }
                    std::fprintf(stderr, "\n");
                }
            }
            std::fprintf(stderr, "[PROG %2d] tick=%u jobs=%u done=%u q256=%u q224=%u q288=%u q320=%u q352=%u f448=%08x cv=%08x f70=%02x f71=%02x f68=%02x f69=%02x f72=%02x f70w=%08x ringw=%x gr=%08x grfl=%02x grren=%08x\n",
                i, rd32(g_base + mgr + 68), rd32(g_base + mgr + 84), rd32(g_base + mgr + 284),
                rd32(g_base + mgr + 256 + 28), rd32(g_base + mgr + 224 + 28),
                rd32(g_base + mgr + 288 + 28), rd32(g_base + mgr + 320 + 28),
                rd32(g_base + mgr + 352 + 28), rd32(g_base + mgr + 448),
                cv, cv ? g_base[cv + 11070] : 0, cv ? g_base[cv + 11071] : 0,
                cv ? g_base[cv + 11068] : 0, cv ? g_base[cv + 11069] : 0,
                cv ? g_base[cv + 11072] : 0, cv ? rd32(g_base + cv + 11068) : 0,
                wptr, grp, grfl, grren);
            std::fprintf(stderr, "[RING %2d] 48=%08x 52=%08x 56=%08x 11072=%02x 11152=%x 13600=%x 13760=%08x 13764=%08x 13768=%08x 13772=%08x 13776=%08x 15308=%08x 15312=%08x 15316=%08x 15320=%08x 15324=%08x 15328=%08x 15332=%08x 15336=%08x 15340=%08x 15344=%08x 13920=%08x 13940=%08x 13944=%08x 17136=%08x 12248=%08x 12256=%08x 24584=%x 24596=%x\n",
                i, rd32(g_base + cv + 48u), rd32(g_base + cv + 52u), rd32(g_base + cv + 56u),
                g_base[cv + 11072u], rd32(g_base + cv + 11152u), rd32(g_base + cv + 13600u),
                rd32(g_base + cv + 13760u), rd32(g_base + cv + 13764u), rd32(g_base + cv + 13768u),
                rd32(g_base + cv + 13772u), rd32(g_base + cv + 13776u),
                rd32(g_base + cv + 15308u), rd32(g_base + cv + 15312u), rd32(g_base + cv + 15316u),
                rd32(g_base + cv + 15320u), rd32(g_base + cv + 15324u), rd32(g_base + cv + 15328u),
                rd32(g_base + cv + 15332u), rd32(g_base + cv + 15336u), rd32(g_base + cv + 15340u),
                rd32(g_base + cv + 15344u), rd32(g_base + cv + 13920u), rd32(g_base + cv + 13940u),
                rd32(g_base + cv + 13944u), rd32(g_base + cv + 17136u), rd32(g_base + cv + 12248u),
                rd32(g_base + cv + 12256u), rd32(g_base + cv + 24584u), rd32(g_base + cv + 24596u));
            std::fprintf(stderr, "[RING2 %2d] 24392=%08x 21940=%08x 23768=%08x 11148=%x 11056=%08x 11069=%02x 11070=%02x 11071=%02x 11072=%02x 11068=%02x 11016=%x\n",
                i, rd32(g_base + cv + 24392u), rd32(g_base + cv + 21940u), rd32(g_base + cv + 23768u),
                rd32(g_base + cv + 11148u), rd32(g_base + cv + 11056u), g_base[cv + 11069u],
                g_base[cv + 11070u], g_base[cv + 11071u], g_base[cv + 11072u], g_base[cv + 11068u],
                rd32(g_base + cv + 11016u));
            std::fprintf(stderr, "[SWAPST %2d] 0=%08x 4=%08x 8=%08x c=%08x 10=%08x 14=%08x 18=%08x 1c=%08x 20=%08x 24=%08x 28=%08x 2c=%08x 30=%08x 34=%08x 38=%08x 3c=%08x 40=%08x 44=%08x 48=%08x 4c=%08x 50=%08x 54=%08x 58=%08x 5c=%08x 60=%08x 64=%08x 68=%08x 6c=%08x 70=%08x 74=%08x 78=%08x 7c=%08x 16c=%08x 170=%08x 178=%08x 180=%08x 184=%08x\n",
                i, rd32(g_base + cv + 11080u), rd32(g_base + cv + 11084u), rd32(g_base + cv + 11088u), rd32(g_base + cv + 11092u), rd32(g_base + cv + 11096u), rd32(g_base + cv + 11100u), rd32(g_base + cv + 11104u), rd32(g_base + cv + 11108u), rd32(g_base + cv + 11112u), rd32(g_base + cv + 11116u), rd32(g_base + cv + 11120u), rd32(g_base + cv + 11124u), rd32(g_base + cv + 11128u), rd32(g_base + cv + 11132u), rd32(g_base + cv + 11136u), rd32(g_base + cv + 11140u), rd32(g_base + cv + 11144u), rd32(g_base + cv + 11148u), rd32(g_base + cv + 11152u), rd32(g_base + cv + 11156u), rd32(g_base + cv + 11160u), rd32(g_base + cv + 11164u), rd32(g_base + cv + 11168u), rd32(g_base + cv + 11172u), rd32(g_base + cv + 11176u), rd32(g_base + cv + 11180u), rd32(g_base + cv + 11184u), rd32(g_base + cv + 11188u), rd32(g_base + cv + 11192u), rd32(g_base + cv + 11196u), rd32(g_base + cv + 11200u), rd32(g_base + cv + 11204u), rd32(g_base + cv + 11444u), rd32(g_base + cv + 11448u), rd32(g_base + cv + 11456u), rd32(g_base + cv + 11464u), rd32(g_base + cv + 11468u));
            std::fflush(stderr);
            uint32_t cvs = cv ? rd32(g_base + cv + 11024) : 0;
            uint32_t cvq = cv ? rd32(g_base + cv + 11028) : 0;
            uint32_t cvp = cv ? rd32(g_base + cv + 11036) : 0;
            std::fprintf(stderr, "[GS %2d] sp=%08x s0=%08x s4=%08x s8=%08x sc=%08x s3c=%08x sq=%08x q0=%08x q10=%08x q14=%08x cur=%08x prev=%08x hang=%08x fl70=%08x 11148=%x 11088=%x\n",
                i, cvs, cvs ? rd32(g_base + cvs) : 0, cvs ? rd32(g_base + cvs + 4) : 0,
                cvs ? rd32(g_base + cvs + 8) : 0, cvs ? rd32(g_base + cvs + 12) : 0,
                cvs ? rd32(g_base + cvs + 0x3c) : 0,
                cvq, cvq ? rd32(g_base + cvq) : 0, cvq ? rd32(g_base + cvq + 16) : 0,
                cvq ? rd32(g_base + cvq + 20) : 0,
                cvp, cv ? rd32(g_base + cv + 11016) : 0, cv ? rd32(g_base + cv + 13832) : 0,
                cv ? rd32(g_base + cv + 11068) : 0, cv ? rd32(g_base + cv + 11148) : 0,
                cv ? rd32(g_base + cv + 11088) : 0);
            std::fprintf(stderr, "[SUB %2d] pend=%d wr=%u rd=%u idx20=%u lastevt=%08x flag68=%08x bf368=%08x bf372=%08x cntYY=%u last338=%08x lock=%08x\n",
                i, (int)rd32(g_base + 0x8436C814u), rd32(g_base + 0x8436C818u), rd32(g_base + 0x8436C81Cu),
                rd32(g_base + 0x8436C810u), rd32(g_base + 0x8436C824u), rd32(g_base + 0x84259DC8u),
                rd32(g_base + 0x84259F40u), rd32(g_base + 0x84259F44u), rd32(g_base + 0x8436C7ECu),
                rd32(g_base + 0x8436C7F0u), rd32(g_base + 0x8436C7E8u));
            std::fflush(stderr);
        }
        if (i == 8 || i == 14 || (i >= 20 && i <= 40 && (i % 2 == 0)) || i == 30 || i == 59 || i == 119) hle_dump_threads();
        if (i == 30 || i == 59) hle_diag_counts();
        if (g_ctx) {
            std::fprintf(stderr, "[MCTX %2d] lr=%08x r1=%08x r3=%08x r4=%08x r5=%08x r6=%08x r12=%08x r29=%08x r31=%08x\n",
                i, g_ctx->lr, g_ctx->r1.u32, g_ctx->r3.u32, g_ctx->r4.u32, g_ctx->r5.u32,
                g_ctx->r6.u32, g_ctx->r12.u32, g_ctx->r29.u32, g_ctx->r31.u32);
            std::fflush(stderr);
        }
    }
    return 0;
}

int main(int argc, char** argv) {
    AddVectoredExceptionHandler(1, vectored); // commit guest pages on demand
    SetUnhandledExceptionFilter(handler);
    // Raise the system timer resolution to 1 ms: guest waits/timeouts are in
    // milliseconds and the default 15.6 ms tick throttles the frame loop.
    {
        HMODULE winmm = LoadLibraryA("winmm.dll");
        if (winmm) {
            typedef UINT (WINAPI *TimeBeginPeriodFn)(UINT);
            auto fn = reinterpret_cast<TimeBeginPeriodFn>(
                reinterpret_cast<void*>(GetProcAddress(winmm, "timeBeginPeriod")));
            if (fn) std::fprintf(stderr, "[TIMER] timeBeginPeriod(1) -> %u\n", fn(1));
        }
        auto tm = [](const char* what, auto&& call) {
            auto t0 = std::chrono::steady_clock::now();
            call();
            double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
            std::fprintf(stderr, "[TIMER] %s wall=%.2fms\n", what, ms);
        };
        tm("Sleep(1)", [] { Sleep(1); });
        tm("sleep_for(1ms)", [] { std::this_thread::sleep_for(std::chrono::milliseconds(1)); });
        tm("Sleep(1)#2", [] { Sleep(1); });
    }
    load_map("G:/pro/recomp/build/mgs5_recomp.map");
    g_main_tid = GetCurrentThreadId();
    const char* imgPath = argc > 1 ? argv[1] : "mgs5_image.bin";
    std::ifstream f(imgPath, std::ios::binary);
    if (!f) { std::fprintf(stderr, "cannot open %s\n", imgPath); return 1; }
    f.seekg(0, std::ios::end);
    size_t sz = (size_t)f.tellg();
    f.seekg(0, std::ios::beg);
    std::fprintf(stdout, "image size: %zu (expected %u)\n", sz, PPC_IMAGE_SIZE);

    // Allocate the full 4 GB guest address space. Guest physical RAM (512 MB)
    // is a shared pagefile-backed section mapped at several virtual windows,
    // mirroring the Xbox 360 memory map:
    //   0x40000000..0x5FFFFFFF  heap / physical RAM window
    //   0xA0000000..0xBFFFFFFF  physical 64k-page alias
    //   0xC0000000..0xDFFFFFFF  physical 16M-page alias (GPU addresses)
    //   0xE0000000..0xFFFFFFFF  physical 4k-page alias
    // The remaining ranges are reserved and committed on demand by the VEH.
    uint8_t* probe = (uint8_t*)VirtualAlloc(nullptr, GUEST_WINDOW, MEM_RESERVE, PAGE_READWRITE);
    if (!probe) { std::fprintf(stderr, "reserve failed (%llu bytes)\n", (unsigned long long)GUEST_WINDOW); return 1; }
    uint8_t* base = probe;
    if (!VirtualFree(probe, 0, MEM_RELEASE)) { std::fprintf(stderr, "probe unmap failed\n"); return 1; }
    HANDLE phys_section = CreateFileMappingW(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE, 0, 0x20000000u, nullptr);
    if (!phys_section) { std::fprintf(stderr, "CreateFileMappingW(512MB) failed (err %lu)\n", GetLastError()); return 1; }
    struct GuestView { uint32_t off; size_t size; };
    const GuestView views[] = {
        {0x40000000u, 0x20000000u},
        {0xA0000000u, 0x20000000u},
        {0xC0000000u, 0x20000000u},
        {0xE0000000u, 0x20000000u},
    };
    for (const auto& v : views) {
        void* mapped = MapViewOfFileEx(phys_section, FILE_MAP_ALL_ACCESS, 0, 0, v.size, base + v.off);
        if (mapped != (void*)(base + v.off)) {
            std::fprintf(stderr, "MapViewOfFileEx at 0x%08x failed (err %lu, got %p)\n", v.off, GetLastError(), mapped);
            return 1;
        }
    }
    struct ReservedGap { uint32_t off; size_t size; };
    const ReservedGap gaps[] = {
        {0x00000000u, 0x40000000u},
        {0x60000000u, 0x40000000u},
    };
    for (const auto& gp : gaps) {
        void* r = VirtualAlloc(base + gp.off, gp.size, MEM_RESERVE, PAGE_READWRITE);
        if (r != (void*)(base + gp.off)) {
            std::fprintf(stderr, "reserve gap 0x%08x failed (err %lu, got %p)\n", gp.off, GetLastError(), r);
            return 1;
        }
    }
    // Commit the hot range up front: image (0x82000000..0x84440000) and the
    // first part of the indirect-call table (0x84440000..0x86000000) -- ~96 MB.
    if (!VirtualAlloc(base + 0x80000000, 0x6000000, MEM_COMMIT, PAGE_READWRITE)) {
        std::fprintf(stderr, "commit of guest hot range failed\n"); return 1;
    }
    // Main thread stack + TLS/PCR must NOT overlap the indirect-call table:
    // the table spans 0x84440000..0x881B0000 (2 bytes per guest code byte),
    // so place stack/TLS above it. Main stack grows down from 0x8C1FF000.
    if (!VirtualAlloc(base + 0x8C000000, 0x200000, MEM_COMMIT, PAGE_READWRITE)) {
        std::fprintf(stderr, "commit of main stack/TLS failed\n"); return 1;
    }
    g_base = base;
    std::fprintf(stdout, "guest window: base=%p, physical aliases 0xA0000000/0xC0000000/0xE0000000 -> 0x40000000\n", base);
    std::fflush(stdout);
    // load image at guest base 0x82000000
    f.read((char*)(base + PPC_IMAGE_BASE), sz);
    f.close();

    PPCContext ctx{};
    ctx.r1.u64 = 0x8C1FF000ULL; // stack top (above call table; grows down)
    ctx.r13.u64 = 0x8C000000ULL; // TLS/PCR block (at bottom of committed stack range)
    ctx.lr = 0;

    // Populate indirect call table from PPCFuncMappings
    for (size_t i = 0; PPCFuncMappings[i].guest != 0; i++) {
        uint32_t addr = PPCFuncMappings[i].guest;
        uint64_t off = (uint64_t)(addr - PPC_CODE_BASE) * 2;
        *(PPCFunc**)(base + PPC_IMAGE_BASE + PPC_IMAGE_SIZE + off) = PPCFuncMappings[i].host;
    }
    hle_patch_imports(base);
    std::fprintf(stdout, "populated func table\n");
    fflush(stdout);

    std::fprintf(stdout, "calling _xstart...\n");
    fflush(stdout);
    g_ctx = &ctx;
    hle_attach_main_thread(ctx, base);
    if (const char* wa = std::getenv("MGS_WATCH_ADDR")) {
        const char* q = wa;
        int slot = 0;
        while (*q && slot < 3) {
            char* end = nullptr;
            uint32_t a = (uint32_t)std::strtoul(q, &end, 16);
            if (end == q) break;
            if (a) {
                g_watch_guest[slot] = a;
                g_watch_hosts[slot] = (uint64_t)(uintptr_t)(base + a);
                std::fprintf(stderr, "[WATCH] armed slot%d guest 0x%X\n", slot, a);
                slot++;
            }
            q = end;
            while (*q == ',' || *q == ' ') q++;
        }
        std::fflush(stderr);
    }
    {
        CONTEXT wc{};
        wc.ContextFlags = CONTEXT_DEBUG_REGISTERS;
        if (GetThreadContext(GetCurrentThread(), &wc)) {
            wc.Dr0 = g_watch_hosts[0]; wc.Dr1 = g_watch_hosts[1];
            wc.Dr2 = g_watch_hosts[2]; wc.Dr3 = g_watch_hosts[3];
            uint32_t dr7 = 0;
            for (int i = 0; i < 4; i++) if (g_watch_hosts[i]) {
                dr7 |= (1u << (2 * i));
                dr7 |= (1u << (16 + 4 * i));
                dr7 |= (3u << (18 + 4 * i));
            }
            wc.Dr7 = dr7;
            SetThreadContext(GetCurrentThread(), &wc);
        }
        g_main_thread_handle = OpenThread(THREAD_SUSPEND_RESUME | THREAD_GET_CONTEXT | THREAD_SET_CONTEXT, FALSE, GetCurrentThreadId());
        CreateThread(nullptr, 0, dynwatch, nullptr, 0, nullptr);
    }
    CreateThread(nullptr, 0, watchdog, nullptr, 0, nullptr);
    _xstart(ctx, base);
    g_stop = true;
    std::fprintf(stdout, "returned from _xstart, lr=%llu\n", (unsigned long long)ctx.lr);
    return 0;
}
