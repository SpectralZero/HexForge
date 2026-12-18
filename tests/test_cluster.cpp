// test_cluster.cpp — entity clustering from a seed (ADR-033).
// Allocates 5 identical structs, clusters from one, requires all 5 found with
// score >= 0.9, and proves the 200-match cap refuses larger result sets.
#include "test_trainer.hpp"
#include "../tool/cluster.hpp"

#include <cstring>
#include <memory>
#include <string>
#include <vector>
#include <windows.h>

namespace {

constexpr uintptr_t kClusterBase = 0x700000;
constexpr size_t kClusterPage = 0x1000;
constexpr DWORD kClusterPid = 999;

struct ClusterFake {
    std::vector<uint8_t> bytes;
    HANDLE handle = (HANDLE)(uintptr_t)0x7000;
    bool available = true;
};

struct ClusterFakeState : std::enable_shared_from_this<ClusterFakeState> {
    ClusterFake fake;
    static ClusterFakeState& self(void* c) { return *static_cast<ClusterFakeState*>(c); }
    static HANDLE open_proc(void* c, DWORD, BOOL, DWORD pid) noexcept {
        auto& s = self(c);
        if (!s.fake.available || pid != kClusterPid) { SetLastError(ERROR_ACCESS_DENIED); return nullptr; }
        return s.fake.handle;
    }
    static BOOL close_handle(void*, HANDLE) noexcept { return TRUE; }
    static DWORD wait_proc(void* c, HANDLE) noexcept { return self(c).fake.available ? WAIT_TIMEOUT : WAIT_OBJECT_0; }
    static DWORD last_error(void*) noexcept { return GetLastError(); }
    static void sys_info(void*, SYSTEM_INFO* si) noexcept {
        *si = {};
        si->dwPageSize = (DWORD)kClusterPage;
        si->dwAllocationGranularity = 0x10000;
        si->lpMinimumApplicationAddress = (LPVOID)kClusterBase;
        si->lpMaximumApplicationAddress = (LPVOID)(kClusterBase + 0x40000 - 1);
    }
    static void native_info(void* c, SYSTEM_INFO* si) noexcept {
        sys_info(c, si);
        si->wProcessorArchitecture = PROCESSOR_ARCHITECTURE_AMD64;
    }
    static SIZE_T query(void*, HANDLE, LPCVOID a, MEMORY_BASIC_INFORMATION* mbi, SIZE_T n) noexcept {
        if (!mbi || n < sizeof(*mbi)) return 0;
        *mbi = {};
        uintptr_t addr = (uintptr_t)a;
        if (addr < kClusterBase || addr >= kClusterBase + 0x40000) return 0;
        mbi->BaseAddress = (LPVOID)kClusterBase;
        mbi->RegionSize = 0x40000;
        mbi->State = MEM_COMMIT;
        mbi->Protect = PAGE_READWRITE;
        mbi->Type = MEM_PRIVATE;
        mbi->AllocationBase = (LPVOID)kClusterBase;
        mbi->AllocationProtect = PAGE_READWRITE;
        return sizeof(*mbi);
    }
    static BOOL read_mem(void* c, HANDLE, LPCVOID a, LPVOID out, SIZE_T n, SIZE_T* got) noexcept {
        auto& b = self(c).fake.bytes;
        uintptr_t addr = (uintptr_t)a;
        if (addr < kClusterBase || addr - kClusterBase > b.size() || n > b.size() - (addr - kClusterBase)) return FALSE;
        memcpy(out, b.data() + (addr - kClusterBase), n);
        if (got) *got = n;
        return TRUE;
    }
    static BOOL prot_mem(void*, HANDLE, LPVOID, SIZE_T, DWORD, DWORD*) noexcept { return FALSE; }
    static BOOL write_mem(void*, HANDLE, LPVOID, LPCVOID, SIZE_T, SIZE_T*) noexcept { return FALSE; }
    static BOOL flush(void*, HANDLE, LPCVOID, SIZE_T) noexcept { return TRUE; }
    static LPVOID alloc(void*, HANDLE, LPVOID, SIZE_T, DWORD, DWORD) noexcept { return nullptr; }
    static BOOL free_mem(void*, HANDLE, LPVOID, SIZE_T, DWORD) noexcept { return TRUE; }
    static BOOL wow(void*, HANDLE, BOOL* out) noexcept { *out = FALSE; return TRUE; }
    static std::vector<hx::ModuleEntry> modules(void*, HANDLE, DWORD) { return {{L"game.exe", kClusterBase, 0x40000, L"game.exe"}}; }
    hx::TargetOps ops() {
        hx::TargetOps o;
        o.context = shared_from_this();
        o.open_process = open_proc;
        o.close_handle = close_handle;
        o.wait_process = wait_proc;
        o.last_error = last_error;
        o.system_info = sys_info;
        o.native_system_info = native_info;
        o.query_memory = query;
        o.protect_memory = prot_mem;
        o.read_memory = read_mem;
        o.write_memory = write_mem;
        o.flush_cache = flush;
        o.alloc_memory = alloc;
        o.free_memory = free_mem;
        o.is_wow64 = wow;
        o.enumerate_modules = modules;
        o.enumerate_modules_checked = [](void* c, HANDLE h, DWORD pid, std::vector<hx::ModuleEntry>& out, size_t cap) {
            if (!cap) return false;
            out = modules(c, h, pid);
            return !out.empty();
        };
        return o;
    }
};

struct Entity {
    uint64_t vtable_like = 0x140001000ULL;  // pointer-like (readable? no: fake must hold it)
    int32_t id = 0;
    float health = 100.0f;
    int32_t flags = 0;
    double speed = 4.5;
    int32_t team = 7;
    int32_t padding = 0;
    int32_t armor = 40;
};

void write_entity(std::vector<uint8_t>& image, size_t at, int id, float health) {
    Entity e;
    e.id = id;
    e.health = health;
    e.flags = 1;
    e.speed = 4.5;
    e.team = 7;
    e.armor = 40;
    // vtable-like pointer points inside the fake image so readability probe works
    e.vtable_like = kClusterBase + 0x100;
    memcpy(image.data() + at, &e, sizeof(e));
}

void write_string_bytes(std::vector<uint8_t>& image, size_t at) {
    memcpy(image.data() + at, "CLUSTER", 7);
}

} // namespace

void test_cluster(const std::function<void(bool, const std::string&)>& check) {
    auto state = std::make_shared<ClusterFakeState>();
    state->fake.bytes.assign(0x40000, 0x00);
    // A small readable object at base+0x100 for the pointer probe.
    write_string_bytes(state->fake.bytes, 0x100);

    // 5 identical structs at known slots, plus a few lookalikes with different fields.
    const size_t stride = 0x200;
    std::vector<size_t> slots = {0x1000, 0x2000, 0x3000, 0x4000, 0x5000};
    for (size_t i = 0; i < slots.size(); ++i) write_entity(state->fake.bytes, slots[i], 100, 100.0f);
    // Lookalike with a different id (same other fields) should score lower.
    write_entity(state->fake.bytes, 0x6000, 555, 100.0f);
    // Random noise.
    for (size_t i = 0x8000; i < 0x8400; ++i) state->fake.bytes[i] = (uint8_t)(i * 37 + 11);
    (void)stride;

    hx::Target target(state->ops());
    std::string error;
    check(target.attach(kClusterPid, error), "cluster: fake target attaches: " + error);

    // Sampling classifies fields heuristically.
    {
        auto fields = hx::sample_cluster_fields(target, kClusterBase + slots[0], sizeof(Entity));
        bool hasPointer = false, hasFloat = false, hasInt = false;
        for (const auto& f : fields) {
            if (f.offset == 0 && f.kind == hx::ClusterFieldKind::Pointer) hasPointer = true;
            if (f.offset == 12 && f.kind == hx::ClusterFieldKind::Float) hasFloat = true;
            if (f.offset == 8 && f.kind == hx::ClusterFieldKind::Int32) hasInt = true;
        }
        check(hasPointer && hasFloat && hasInt,
              "cluster: sampling heuristics identify pointer, float and int fields around the seed");
        check(!fields.empty() && hx::cluster_field_text(fields[0]).find("+0x0") != std::string::npos,
              "cluster: field signature text names offset and kind");
    }

    // Cluster from slot 0: all 5 identical structs found and scored >= 0.9.
    {
        hx::ClusterOptions options;
        options.objectSize = sizeof(Entity);
        options.matchCap = hx::kClusterMaxMatches;
        options.minScore = 0.0;
        auto result = hx::cluster_from_seed(target, kClusterBase + slots[0], options);
        check(result.ok, "cluster: clustering from the seed succeeds: " + result.error);
        size_t highScore = 0, highNamed = 0;
        for (size_t i = 0; i < slots.size(); ++i) {
            bool found = false;
            for (const auto& m : result.matches) {
                if (m.addr == kClusterBase + slots[i]) {
                    found = true;
                    if (m.score >= 0.9) ++highScore;
                    break;
                }
            }
            if (found) ++highNamed;
        }
        check(highNamed == 5, "cluster: all 5 identical structs are found");
        check(highScore == 5, "cluster: all 5 identical structs score >= 0.9");
        // The lookalike with a different id is present but scores lower.
        double lookalikeScore = -1.0;
        for (const auto& m : result.matches)
            if (m.addr == kClusterBase + 0x6000) lookalikeScore = m.score;
        check(lookalikeScore < 0.95, "cluster: a lookalike with a changed field scores below the identical objects");
        auto addrs = hx::cluster_addresses(result);
        check(addrs.size() == result.matches.size() && !addrs.empty(),
              "cluster: address list matches the match table size");
        // The seed itself is not returned as a duplicate match.
        bool containsSeed = false, seedOnce = true;
        int seedCount = 0;
        for (const auto& m : result.matches) if (m.addr == kClusterBase + slots[0]) { containsSeed = true; ++seedCount; }
        seedOnce = seedCount == 1;
        check(containsSeed && seedOnce, "cluster: the seed object is part of its own cluster exactly once");
    }

    // Refusals: bad seed, bad size, bad cap, >200 matches.
    {
        hx::ClusterOptions badCap;
        badCap.objectSize = sizeof(Entity);
        badCap.matchCap = 201;
        auto r = hx::cluster_from_seed(target, kClusterBase + slots[0], badCap);
        check(!r.ok && r.error.find("cap") != std::string::npos,
              "cluster: a match cap above 200 is refused");

        hx::ClusterOptions badSize;
        badSize.objectSize = 0;
        r = hx::cluster_from_seed(target, kClusterBase + slots[0], badSize);
        check(!r.ok && r.error.find("object size") != std::string::npos, "cluster: zero object size is refused");

        r = hx::cluster_from_seed(target, kClusterBase + 0x50000, hx::ClusterOptions{});
        check(!r.ok && r.error.find("unreadable") != std::string::npos, "cluster: unreadable seed is refused");

        r = hx::cluster_from_seed(target, 0, hx::ClusterOptions{});
        check(!r.ok && r.error.find("zero") != std::string::npos, "cluster: zero seed is refused");
    }

    // Cap refusal: 205 identical objects exceed the 200-match cap.
    {
        for (size_t i = 0; i < 205; ++i) {
            const size_t at = 0x10000 + i * 0x100;
            write_entity(state->fake.bytes, at, 100, 100.0f);
        }
        hx::ClusterOptions options;
        options.objectSize = sizeof(Entity);
        options.matchCap = hx::kClusterMaxMatches;
        options.minScore = 0.0;
        auto result = hx::cluster_from_seed(target, kClusterBase + slots[0], options);
        // Either refused with the cap message, or capped and refused per the contract.
        check(!result.ok && result.error.find("200-match cap") != std::string::npos && result.matches.empty(),
              "cluster: more than 200 matches is refused (cap refusal)");

        // Custom smaller matchCap is enforced strictly (no +1 overflow after seed insertion).
        hx::ClusterOptions smallCap;
        smallCap.objectSize = sizeof(Entity);
        smallCap.matchCap = 3;
        smallCap.minScore = 0.8;
        auto smallRes = hx::cluster_from_seed(target, kClusterBase + slots[0], smallCap);
        check(!smallRes.ok && smallRes.matches.empty(),
              "cluster: custom matchCap=3 refuses when more than 3 matches exist");
    }

    target.detach();
}
