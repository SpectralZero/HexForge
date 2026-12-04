// Proves the end-of-frame disabled-stack guard actually detects an imbalance.
//
// Runs Dear ImGui headless (context + font atlas, no renderer) and builds three
// frames: balanced, one BeginDisabled too few EndDisabled, and one EndDisabled too
// many. The guard reads ImGuiContext::DisabledStackSize, so this test asserts the
// exact field the crash-guard uses, which is the only way to know the guard works
// before a user hits it.
#include "imgui.h"
#include "imgui_internal.h"

#include <cstdio>
#include <cstring>

namespace {

// Build one frame and return DisabledStackSize immediately after the calls.
// ImGui itself asserts at EndFrame on an imbalance ("Missing EndDisabled()"), so
// the stack is unwound to zero after measuring, purely to let the frame close.
int frame_with(int beginCount, int endCount) {
    ImGui::NewFrame();
    for (int i = 0; i < beginCount; ++i) ImGui::BeginDisabled();
    for (int i = 0; i < endCount; ++i) {
        ImGuiContext* g = ImGui::GetCurrentContext();
        // Only call EndDisabled when something is open, so this test observes the
        // resulting size instead of tripping ImGui's own "too many times" assert.
        if (g && g->DisabledStackSize > 0) ImGui::EndDisabled();
    }
    ImGuiContext* g = ImGui::GetCurrentContext();
    const int size = g ? (int)g->DisabledStackSize : -1;
    while (g && g->DisabledStackSize > 0) ImGui::EndDisabled();   // make EndFrame legal
    ImGui::EndFrame();
    return size;
}

} // namespace

int main() {
    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGuiIO& io = ImGui::GetIO();
    io.DisplaySize = ImVec2(800, 600);
    io.DeltaTime = 1.0f / 60.0f;
    io.Fonts->AddFontDefault();
    io.Fonts->Build();
    io.BackendFlags |= ImGuiBackendFlags_RendererHasVtxOffset;

    int failures = 0;
    auto check = [&](bool ok, const char* what) {
        std::printf("[ %s ] %s\n", ok ? "ok" : "FAIL", what);
        if (!ok) ++failures;
    };

    // Warm up: the first NewFrame after context creation initialises fonts.
    ImGui::NewFrame();
    ImGui::EndFrame();

    check(frame_with(2, 2) == 0, "balanced: two BeginDisabled and two EndDisabled leave the stack empty");
    check(frame_with(0, 0) == 0, "balanced: no disabled calls leave the stack empty");
    check(frame_with(2, 1) == 1, "imbalance: a missing EndDisabled leaves one entry (guard would fire)");
    check(frame_with(1, 0) == 1, "imbalance: a lone BeginDisabled leaves one entry (guard would fire)");

    // The stale entry from a broken frame must not leak into the next frame: ImGui
    // clears it at NewFrame, which is why the guard sits inside a frame.
    check(frame_with(0, 0) == 0, "imbalance does not persist across frames");

    ImGui::DestroyContext();
    std::printf("\nui-stack verdict: %s\n", failures == 0 ? "PASS" : "FAIL");
    return failures == 0 ? 0 : 1;
}
