// B4 measured scan baseline.
//
// Runs the shipped scanner against this process's own committed memory (a real
// address space with real region protections/types) over a planted array with a
// known sentinel, so the numbers are reproducible without an external target:
//
//   hexforge_scan_bench [iterations]
//
// It reports, per stage: wall time, eligible bytes, MB/s, hit count, and whether
// every planted sentinel address was found. It also runs scan_paths_agree(), the
// AVX2-vs-scalar equivalence proof, because B4's gate is "scalar/AVX identical
// results plus measured resources" — not throughput alone.
//
// The "next-scan A/B" line is the page-batching measurement: it reads the same
// candidate addresses one at a time (the old syscall-per-candidate cost) and
// compares that against the batched next_scan in the same run, so external host
// load cancels out.
//
// Scope note: scanning the tool's own process is read-only and never reserves a
// debugger. The eligible-byte volume mirrors backend.cpp is_readable(); if that
// filter changes, this harness must be updated or its MB/s numbers lose meaning.
#include "../tool/backend.hpp"

#include <windows.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

namespace {

constexpr uint32_t kSentinel = 0x5A5A5A5Au;
constexpr size_t kPlantedWords = 2u << 20;  // 8 MiB planted array
constexpr size_t kSentinelStride = 4096;    // one sentinel per 16 KiB of array
constexpr int kTimedRuns = 5;

bool is_readable(uint32_t protect) {
    if (protect & PAGE_GUARD) return false;
    const uint32_t b = protect & 0xFF;
    return b == PAGE_READONLY || b == PAGE_READWRITE || b == PAGE_WRITECOPY ||
           b == PAGE_EXECUTE_READ || b == PAGE_EXECUTE_READWRITE || b == PAGE_EXECUTE_WRITECOPY;
}

double ms_since(std::chrono::steady_clock::time_point start) {
    return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
}

void row(const char* stage, int run, double ms, uint64_t bytes, size_t hits, bool ok) {
    const double mb = static_cast<double>(bytes) / (1024.0 * 1024.0);
    const double mbps = ms > 0.0 ? mb / (ms / 1000.0) : 0.0;
    std::printf("%-26s %2d  %9.1f ms  %8.1f MiB  %8.1f MiB/s  %9zu hits  %s\n",
                stage, run, ms, mb, mbps, hits, ok ? "ok" : "MISSING");
}

} // namespace

int main(int argc, char** argv) {
    const int iterations = argc > 1 ? std::max(1, std::atoi(argv[1])) : kTimedRuns;

    hx::Target target;
    std::string error;
    const DWORD self = GetCurrentProcessId();
    if (!target.attach(static_cast<uint32_t>(self), error)) {
        std::printf("scan-bench: attach to own process %lu failed: %s\n",
                    static_cast<unsigned long>(self), error.c_str());
        return 2;
    }

    // Plant a sparse sentinel so hits are few and addressable, then verify the
    // scan finds every one of them (a fast but wrong scan must not pass).
    std::vector<uint32_t> planted(kPlantedWords, 0x11223344u);
    std::vector<uintptr_t> sentinels;
    for (size_t i = kSentinelStride / sizeof(uint32_t); i + 1 < planted.size();
         i += kSentinelStride / sizeof(uint32_t)) {
        planted[i] = kSentinel;
        sentinels.push_back(reinterpret_cast<uintptr_t>(&planted[i]));
    }

    // Eligible volume, mirroring the scanner's own readable filter.
    uint64_t eligible = 0;
    size_t regions = 0;
    for (const auto& r : target.regions()) {
        if (!is_readable(r.protect)) continue;
        eligible += r.size;
        ++regions;
    }

    std::printf("hexforge scan benchmark\n");
    std::printf("date        : %04d-%02d-%02d\n", 2026, 12, 2);
    std::printf("build       : %s\n",
#if defined(_DEBUG)
                "Debug"
#else
                "Release"
#endif
    );
    std::printf("arch        : %s\n",
#if defined(_M_X64) || defined(__x86_64__)
                "x64"
#else
                "x86"
#endif
    );
    SYSTEM_INFO si{};
    GetSystemInfo(&si);
    std::printf("cpus        : %lu logical, page %lu\n",
                static_cast<unsigned long>(si.dwNumberOfProcessors),
                static_cast<unsigned long>(si.dwPageSize));
    std::printf("self pid    : %lu\n", static_cast<unsigned long>(self));
    std::printf("regions     : %zu readable, %.1f MiB eligible\n", regions,
                static_cast<double>(eligible) / (1024.0 * 1024.0));
    std::printf("planted     : %.1f MiB, %zu sentinels of 0x%08X\n\n",
                static_cast<double>(planted.size() * sizeof(uint32_t)) / (1024.0 * 1024.0),
                sentinels.size(), kSentinel);

    // B4 correctness half: AVX2 and scalar must agree exactly.
    std::string detail;
    const bool agree = hx::scan_paths_agree(detail);
    std::printf("equivalence : %s (%s)\n\n", agree ? "PASS" : "FAIL", detail.c_str());

    auto all_sentinels_present = [&]() {
        auto hits = target.results_snapshot(static_cast<size_t>(-1));
        std::sort(hits.begin(), hits.end());
        for (uintptr_t a : sentinels)
            if (!std::binary_search(hits.begin(), hits.end(), a)) return false;
        return true;
    };

    // Stage 1: exact I32 first scan (AVX2 fast path when the host has it).
    bool exactOk = true;
    std::vector<double> exactMs;
    for (int i = 0; i < iterations; ++i) {
        const auto start = std::chrono::steady_clock::now();
        const size_t hits = target.first_scan(hx::ScanType::I32, static_cast<double>(kSentinel), false);
        const double ms = ms_since(start);
        const bool found = hits >= sentinels.size() && all_sentinels_present();
        exactOk = exactOk && found;
        exactMs.push_back(ms);
        row("exact i32 first", i + 1, ms, eligible, hits, found);
    }
    if (!exactMs.empty()) {
        auto sorted = exactMs;
        std::sort(sorted.begin(), sorted.end());
        std::printf("%-26s --  min %.1f / median %.1f / max %.1f ms\n", "exact i32 summary",
                    sorted.front(), sorted[sorted.size() / 2], sorted.back());
    }

    // Stage 2: unknown-value capture + unchanged next scan (the two-pass path).
    bool unknownOk = true;
    {
        const auto start = std::chrono::steady_clock::now();
        const size_t first = target.first_scan_unknown(hx::ScanType::I32, false);
        const double ms = ms_since(start);
        unknownOk = first > 0;
        row("unknown first", 1, ms, eligible, first, unknownOk);

        const auto nextStart = std::chrono::steady_clock::now();
        const size_t second = target.next_scan(hx::ScanCompare::Unchanged, hx::ScanValue{static_cast<int64_t>(0)});
        const double nextMs = ms_since(nextStart);
        row("unchanged next", 1, nextMs, eligible, second, second > 0);

        // In-run A/B: the same candidate addresses read one at a time (the old
        // syscall-per-candidate cost), measured on the same host state so the
        // ratio cannot be blamed on external load.
        auto candidates = target.results_snapshot(2000000);
        if (!candidates.empty() && second > 0) {
            const auto refStart = std::chrono::steady_clock::now();
            uint64_t sink = 0;
            for (uintptr_t address : candidates) {
                uint32_t value = 0;
                if (target.read(address, &value, sizeof(value))) sink += value;
            }
            const double refMs = ms_since(refStart);
            const double scaledMs = nextMs * (static_cast<double>(candidates.size()) / static_cast<double>(second));
            char ratio[32];
            std::snprintf(ratio, sizeof(ratio), "x%.1f", scaledMs > 0.0 ? refMs / scaledMs : 0.0);
            std::printf("%-26s --  %zu of %zu candidates: per-candidate %.1f ms, batched %.1f ms  (%s)\n",
                        "next-scan A/B", candidates.size(), second, refMs, scaledMs, ratio);
            (void)sink;
        }
    }

    // Stage 3: AOB pattern over the planted array (the byte-granular path).
    {
        std::vector<uint8_t> pattern;
        std::vector<bool> mask;
        for (int b = 0; b < 4; ++b) {
            pattern.push_back(static_cast<uint8_t>(kSentinel >> (b * 8)));
            mask.push_back(true);
        }
        const auto start = std::chrono::steady_clock::now();
        const size_t hits = target.aob_scan(pattern, mask, false);
        const double ms = ms_since(start);
        row("aob 4-byte", 1, ms, eligible, hits, hits >= sentinels.size());
    }

    target.detach(&error);

    std::printf("\nnotes: hits include copies of the sentinel that the previous pass's freed 16 MiB\n"
                "       read buffers left in this process, so only 'ok' (every planted sentinel\n"
                "       present) is a correctness signal. Eligible bytes mirror backend.cpp\n"
                "       is_readable(); MB/s is eligible-bytes/time, not peak DRAM bandwidth.\n");
    std::printf("\nverdict: equivalence=%s exact-sentinels=%s unknown=%s\n",
                agree ? "PASS" : "FAIL", exactOk ? "PASS" : "FAIL", unknownOk ? "PASS" : "FAIL");
    return (agree && exactOk) ? 0 : 1;
}
