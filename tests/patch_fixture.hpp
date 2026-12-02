#pragma once

#include <Windows.h>
#include <cstddef>
#include <cstdint>
#include <type_traits>

namespace hx::fixture {

inline constexpr DWORD kMagic = 0x58465848; // "HXFX" in little-endian memory.
inline constexpr DWORD kVersion = 3;

enum class Status : LONG {
    Initializing = 0,
    Running = 1,
    Stopped = 2,
    Failed = 3,
};

// The parent zeroes the mapping and sets magic/version/size before launch.
// ready is a startup latch: its Interlocked publication makes addresses/PID
// visible. Read/write live flags and counters with Win32 Interlocked operations.
// The parent controls stop/holdCallee; the child also sets stop on failure.
struct alignas(8) SharedState {
    DWORD magic;
    DWORD version;
    DWORD size;
    DWORD processId;
    volatile LONG ready;
    volatile LONG stop;
    volatile LONG holdCallee;
    volatile LONG status; // Status; final state is published after all joins.
    volatile LONG errorCode; // First Win32 error, or ERROR_INVALID_DATA for a bad result.
    volatile LONG lastBadResult;
    volatile LONG64 originalCalls;
    volatile LONG64 modifiedCalls;
    volatile LONG64 badResults;
    volatile LONG64 threadsCreated;
    volatile LONG64 inCallee;
    volatile LONG64 totalCalls;
    uintptr_t codeSite;
    uintptr_t calleeSite;
    uintptr_t stateAddress; // Child view base; parent and child views can differ.
    uintptr_t leafCalleeSite;
    volatile LONG64 leafHold;
    volatile LONG64 leafInCallee;
    uintptr_t dataDecoySite; // Writable NX image data, never executed or counted.
};

static_assert(sizeof(LONG) == 4 && sizeof(LONG64) == 8 && sizeof(uintptr_t) == 8,
              "The patch fixture protocol requires Windows x64.");
static_assert(std::is_standard_layout_v<SharedState> && std::is_trivial_v<SharedState>);
static_assert(alignof(SharedState) == 8 && sizeof(SharedState) == 144);
static_assert(offsetof(SharedState, ready) == 16);
static_assert(offsetof(SharedState, originalCalls) == 40);
static_assert(offsetof(SharedState, modifiedCalls) == 48);
static_assert(offsetof(SharedState, badResults) == 56);
static_assert(offsetof(SharedState, threadsCreated) == 64);
static_assert(offsetof(SharedState, inCallee) == 72);
static_assert(offsetof(SharedState, totalCalls) == 80);
static_assert(offsetof(SharedState, codeSite) == 88 && offsetof(SharedState, calleeSite) == 96);
static_assert(offsetof(SharedState, stateAddress) == 104);
static_assert(offsetof(SharedState, leafCalleeSite) == 112 && offsetof(SharedState, leafHold) == 120 &&
              offsetof(SharedState, leafInCallee) == 128);
static_assert(offsetof(SharedState, dataDecoySite) == 136);

} // namespace hx::fixture
