// app_state.hpp — shared application state for the Hexforge tool UI.
//
// App was extracted verbatim from app.cpp so the tab renderers can live in
// their own translation units and take `App&`. This header changes nothing
// about the state; it only gives it a name that more than one .cpp can see.
#pragma once

#include "backend.hpp"
#include "ipc.hpp"
#include "trainer.hpp"
#include "autoasm.hpp"
#include "xref_index.hpp"
#include "trainer_layout.hpp"
#include "ct_import.hpp"
#include "ct_tree.hpp"
#include "theme.hpp"
#include "snapshot.hpp"
#include "pe_target.hpp"
#include "symbol_store.hpp"
#include "call_graph.hpp"
#include "re_workflows.hpp"
#include "project.hpp"
#include "cheat_health.hpp"
#include "code_editor.hpp"
#include "cluster.hpp"

#include <windows.h>

#include <atomic>
#include <cstdint>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_set>
#include <vector>

// ── struct dissector model ───────────────────────────────────────────────────
// A dissected object is an explicit list of named, typed fields rather than a
// fixed grid. That is what lets you record what you learned ("+0x14 = ammo")
// and reuse it next session.
struct StructField {
    int offset = 0;
    int type = 0;            // index into kFieldTypes
    char name[48] = "";
};

// ── application state ────────────────────────────────────────────────────────
struct App {
    hx::Target target;
    std::shared_ptr<hx::PeImageInfo> staticPe; // non-null when attached to a static PE file (ADR-039)
    hx::SymbolStore symbols;                   // local PDB symbol resolver (ADR-040)
    std::atomic<bool> symLoading{false};
    std::mutex symMtx;
    std::string symStatus;
    std::thread symThread;
    uintptr_t symPendingXrefBase = 0;
    std::wstring symPendingXrefMod;
    std::vector<hx::ProcEntry> procs;
    char procFilter[128] = "";
    uint32_t selectedPid = 0;
    std::string selectedName;
    std::string attachedName;   // exe name of the currently attached target

    std::vector<hx::ModuleEntry> modules;
    std::vector<hx::RegionEntry> regions;

    int scanType = 2;        // int32
    int scanCompare = 0;     // exact
    int scanKind = 0;        // 0 value, 1 AOB pattern, 2 string
    char scanValue[64] = "";
    char setValue[64] = "";
    char aobText[256] = "";
    char strText[128] = "";
    bool strUtf16 = false;
    bool writableOnly = true;
    std::string scanStatus = "no scan yet";
    // Worker threads must not touch scanStatus (a std::string the UI reads every
    // frame): that is a heap race that can abort the process. Workers publish the
    // count here; the UI thread formats the status from it.
    std::atomic<size_t> scanResultCount{0};
    std::atomic<bool> scanResultCancelled{false};
    std::atomic<bool> scanJustFinished{false};   // UI thread formats the status
    bool hasScanned = false;

    // live single-address write (poke) opened from a scanner result
    uintptr_t editAddr = 0;
    hx::ScanType editType = hx::ScanType::I32;
    uint32_t editPid = 0;
    char editBuf[64] = "";
    bool wantEditPopup = false;

    // background scan worker
    std::thread scanThread;
    std::atomic<bool> scanning{false};
    std::atomic<bool> scanCancel{false};
    std::atomic<float> scanProgress{0.0f};
    size_t scanPage = 0;         // result paging (500 per page)

    char hexAddr[128] = "";
    std::string hexStatus;
    uint8_t hexBuf[4096] = {};
    uint8_t hexPrev[4096] = {};
    bool hexRowOk[256] = {};     // readability per 16-byte row
    bool hexHasPrev = false;
    bool hexAuto = false;
    bool hexValid = false;
    int hexBytes = 512;          // bytes shown (multiple of 16)
    int hexSel = -1;             // selected byte offset for editing
    char hexEditByte[8] = "";
    uintptr_t hexBase = 0;       // base address currently shown

    // pointer scanner
    char ptrAddr[32] = "";
    int ptrLevels = 3;
    int64_t ptrMaxOff = 0x1000;
    std::vector<hx::PtrChain> ptrChains;
    std::string ptrStatus = "no pointer scan yet";
    // Background worker: a deep scan on a big game takes 30-60s, which used to
    // freeze the whole window.
    std::thread ptrThread;
    std::atomic<bool> ptrScanning{false};
    std::atomic<bool> ptrCancel{false};
    std::atomic<float> ptrProgress{0.0f};
    std::vector<hx::PtrChain> ptrPending;      // worker output, moved under ptrMtx
    std::mutex ptrMtx;
    std::atomic<bool> ptrDone{false};           // worker publication flag
    int ptrMaxResults = 5000;
    // Resolution is cached, not recomputed every frame: with thousands of chains
    // that would be thousands of ReadProcessMemory calls per frame.
    std::vector<uintptr_t> ptrResolved;
    // Revalidation job: pinned session, cancellable, explicit outcome. Separate
    // from the scan worker so a scan and a revalidation cannot both own the UI.
    std::thread ptrRevalThread;
    std::atomic<bool> ptrRevalidating{false};
    std::atomic<bool> ptrRevalCancel{false};
    std::atomic<float> ptrRevalProgress{0.0f};
    std::mutex ptrRevalMtx;
    std::vector<uintptr_t> ptrRevalPending;
    hx::RevalidateReport ptrRevalReport;
    std::atomic<bool> ptrRevalDone{false};
    bool ptrOnlyWorking = false;
    int ptrCheatType = 2;
    uintptr_t ptrScanTarget = 0;

    // disassembler
    char disasmAddr[128] = "";
    std::vector<std::string> disasmLines;
    std::vector<std::pair<uintptr_t, int>> disasmMeta;   // (addr, length) per line
    std::vector<uintptr_t> disasmTarget;                 // branch target per line (0 = none)
    std::vector<std::string> disasmHistory;              // back-navigation stack
    std::vector<std::string> disasmForward;              // forward-navigation stack
    bool disasmCompact = false;
    uintptr_t disasmCallersFor = 0;
    std::vector<uintptr_t> disasmCallers;
    bool disasmCallersOpen = false;
    // .pdata functions & 2-hop call tree (ADR-041)
    uintptr_t disasmFuncsModBase = 0;
    std::vector<hx::FunctionEntry> disasmFuncs;
    bool disasmFuncsOpen = false;
    char disasmFuncsFilter[96] = "";
    hx::CallTreeNode disasmCallTree;
    std::vector<hx::CallEdge> disasmTreeCallers;
    bool disasmCallTreeOpen = false;
    // C1: Trace Diff (ADR-044)
    std::string traceBaselineJson;
    std::vector<hx::TraceDiffRow> traceDiffRows;
    // C2: Live Struct Diff & Instance Compare (ADR-045)
    std::vector<uint8_t> structBaselineBuf;
    bool structChangedOnly = false;
    char structCompareAddr[32] = "";
    uintptr_t disasmLast = 0;                            // last address disassembled

    // code patches (for revert)
    struct Patch { uintptr_t addr; std::vector<uint8_t> orig; std::string desc;
                   std::vector<uint32_t> boundaries; uintptr_t cave = 0; };
    std::vector<Patch> patches;


    // auto assembler (code caves)
    // auto assembler (code caves). 64 KB: a real multi-hook script with pushad
    // blocks and several caves outgrows a few KB quickly. Every use goes through
    // sizeof(), so this is the only place the limit is defined.
    char aaName[64] = "cheat 1";
    char aaCode[65536] =
        "// Auto Assembler - allocate a code cave and redirect game code into it.\n"
        "// Fastest way in: Find Writes -> Disasm -> right-click -> \"Create code cave here\".\n"
        "// That fills this box with a working script for the real instruction.\n"
        "//\n"
        "// Manual example (replace the module/offset and the original bytes):\n"
        "//\n"
        "// [ENABLE]\n"
        "// alloc(newmem, 256, \"game.exe\"+1A2B3C)\n"
        "// label(returnhere)\n"
        "//\n"
        "// newmem:\n"
        "//   mov [rcx+14], 999        // your logic (offsets hex, values decimal)\n"
        "//   db 29 41 40              // the original instruction\n"
        "//   jmp returnhere\n"
        "//\n"
        "// \"game.exe\"+1A2B3C:\n"
        "//   jmp newmem\n"
        "//   nop                      // pad to the original length\n"
        "//\n"
        "// returnhere:\n"
        "// [DISABLE]\n";
    std::vector<hx::ActiveScript> aaActive;
    std::string aaStatus = "no script run yet";
    std::vector<std::string> aaNotes;
    int aaErrLine = 0;
    bool aaErr = false;
    hx::CodeEditorState aaEditor;
    bool aaShowRefPanel = true;
    hx::CodeEditorState luaEditor;
    // Admit a decoded, stack-balanced cave body that is wider than the default
    // leaf form. Expert only removes the policy refusal; every structural check
    // (decode, stack, continuation, branch targets, RIP-relative) still applies.
    bool aaExpert = false;

    // Auto Asm runs its AOB/template work on this worker so a large module scan
    // cannot freeze the UI. The UI polls aaDone and publishes the result.
    std::thread aaThread;
    std::atomic<bool> aaRunning{false};
    std::atomic<bool> aaCancel{false};
    std::atomic<float> aaProgress{0.0f};
    std::mutex aaMtx;
    std::atomic<bool> aaDone{false};
    bool aaJobDry = false;
    bool aaJobOk = false;
    int aaJobLine = 0;
    std::string aaJobError;
    std::vector<std::string> aaJobNotes;
    hx::ActiveScript aaJobScript;

    // struct dissector
    char structAddr[32] = "";
    int structRows = 16;             // rows produced by Analyze
    int structStep = 8;              // bytes per analyzed row (4 or 8)
    std::vector<StructField> structFields;
    std::vector<uintptr_t> structBack;   // follow-pointer history
    std::string structClass;             // RTTI class name, when detectable
    char structNameBuf[96] = "";         // editable struct name for C++ export / layout
    std::string structLastExport;
    int structNewFieldType = 0;
    char structNewFieldOffBuf[24] = "";
    char structNewFieldName[64] = "";
    bool structOpenAddPopup = false;
    std::string structStatus;
    int structEdit = -1;                 // field index being value-edited
    uintptr_t structEditBase = 0;
    uintptr_t structEditAddr = 0;
    int structEditOffset = 0;
    int structEditType = -1;
    uint32_t structEditPid = 0;
    char structEditBuf[128] = "";

    // Trainer window layout editor (Phase F). Column count, button size, accent,
    // and per-cheat order/visibility for the exported trainer UI.
    hx::TrainerLayout layout;
    int layoutCheat = 0;
    bool layoutDirty = false;

    // Replace-instruction editor (Disasm tab). Safe mode analyses flags/stack;
    // advanced bypasses the analysis but still uses thread-stopped writes.
    char replaceAddr[32] = "";
    char replaceCode[512] = "";
    bool replaceAdvanced = false;

    // Module+RVA annotations (labels/comments). Persisted per target executable
    // name so a layout of one game does not leak into another.
    hx::XrefStore xrefs;
    std::vector<std::wstring> xrefStale;   // modules whose recorded build differs
    bool xrefLoaded = false;
    bool xrefAutoLoad = false;   // attach happened; load on next Disasm frame
    char xrefText[hx::XrefStore::kMaxText + 1] = "";


    // modules: selected module + its exports
    uintptr_t modSel = 0;
    std::string modSelName;
    std::vector<hx::Target::ExportEntry> modExports;
    std::vector<hx::ImportEntry> modImports;
    char modFilter[64] = "";
    char modImportFilter[64] = "";

    // Module strings & string XREFs (ADR-047)
    uintptr_t modStringsBase = 0;
    int modStringMinLen = 4;
    char modStringFilter[96] = "";
    std::vector<hx::ModuleStringEntry> modStrings;
    std::vector<hx::StringXref> modStringRefs;
    uintptr_t modStringRefAddr = 0;
    std::string modStringRefText;
    // Import FF 15 indirect-call XREFs (ADR-049)
    std::vector<hx::StringXref> modImportCallers;
    uintptr_t modImportCallerSlot = 0;
    std::string modImportCallerName;
    std::string modStringStatus;
    std::atomic<bool> modStringBusy{false};
    std::atomic<bool> modStringCancel{false};
    std::mutex modStringMtx;
    std::thread modStringThread;

    // find-what-writes
    hx::DebugWatch watch;
    char watchAddr[32] = "";
    int watchSize = 4;
    bool watchWrite = true;
    // Find Writes is the only feature that arms a CPU hardware breakpoint (DR0)
    // and therefore the only one exposed to the Windows debug-detach window
    // (LLVM PR #115712). It is opt-in: the operator must acknowledge the
    // documented failure mode before a watch can start.
    bool watchRiskAck = false;
    int watchSelected = -1;          // row whose captured context is being inspected
    char watchInspectOff[16] = "20"; // signed hex offset for [reg+offset]
    int watchMode = 0;               // 0 = Hardware BP (default), 1 = VEH+DR0 (opt-in, ADR-053)
    bool vehWatchRunning = false;
    std::vector<hx::WriteHit> vehHits;
    uint64_t vehDropped = 0;
    std::string vehStatus = "idle (VEH+DR0 opt-in)";
    double vehNextPoll = 0.0;
    // Auto-Track: Ctrl+F5/F6/F7 narrow an unknown value without alt-tabbing.
    bool autoTrackArmed = false;
    // Game values (health, ammo) live in heap memory, not inside the main module.
    // Scoping Auto-Track to the module made the first scan miss the value entirely,
    // so a 'decreased' step dropped the candidate set to zero. Scan the whole
    // process's writable memory by default, which is where the values are.
    bool autoTrackMainModule = false;

    // quick watch list (live, not exported)
    std::vector<hx::Cheat> watches;

    // settings
    hx::ThemeId theme = hx::ThemeId::Obsidian;  // curated palette, persisted by slug
    int accent = 0;              // legacy accent index; the brand violet is now fixed
    bool settingsLoaded = false;
    // Expert mode: the operator accepted the one-time risk acknowledgement, so
    // newly created advanced features are pre-acknowledged instead of blocked.
    bool expertMode = false;
    bool expertPromptOpen = false;

    // toast notifications
    struct Toast { std::string text; double start; double expire; };
    std::vector<Toast> toasts;
    void toast(const std::string& s) {
        const double now = (double)GetTickCount64() / 1000.0;
        toasts.push_back({s, now, now + 3.0});
    }

    // runtime (injected engine over IPC)
    hx::RuntimeClient rt;
    char luaCode[4096] =
        "local p = umf.resolve(\"kernel32.dll\", \"GetProcAddress\")\n"
        "umf.log(\"GetProcAddress @ \" .. tostring(p))\n";
    std::string rtOutput;
    int luaSnippet = 0;
    // Interactive Lua REPL: one-line prompt with history, and a running transcript.
    char luaPrompt[1024] = "";
    std::vector<std::string> luaHistory;
    int luaHistoryIndex = -1;
    std::string luaTranscript;
    int luaErrorLine = 0;
    // Async Lua: evalLua runs on a runtime worker, so a long scan never blocks
    // this UI or trips the 5s RPC watchdog. Pending id 0 = idle.
    uint64_t luaPending = 0;
    uint64_t luaPendingStart = 0;
    std::string luaPendingCode;
    bool luaPendingRepl = false;
    int luaPendingCheat = -1;   // >=0: the reply belongs to this Lua cheat's toggle
    bool luaPendingEnable = false;
    float rtLogHeight = 300.0f;   // resizable Runtime log-stream height
    // Auto-run a saved script when the runtime connects. Persisted in the ini so
    // a permanent cheat script runs on every injection without pasting it.
    char luaScriptPath[MAX_PATH] = "";
    bool luaRunOnConnect = false;
    bool luaAutoRan = false;      // reset on disconnect, fires once per connection
    // Mod packager inputs (Phase F).
    char modManifestPath[MAX_PATH] = "";
    char modEntryPath[MAX_PATH] = "";
    char modOutPath[MAX_PATH] = "";
    std::string modPackageStatus;
    // Editable tree over the most recent .CT import (Phase F).
    hx::CtImportResult ctLastImport;
    hx::CtTreeEditor ctTree;
    bool ctTreeBuilt = false;
    char ctTreeRename[96] = "";
    int ctTreeRenaming = -1;
    // Hook inspector: last snapshot plus a slow poll so a busy hook does not cost
    // an IPC round trip every frame.
    std::string hookInspectJson;
    double hookInspectAt = 0.0;
    // In-game overlay: rows are pushed to the runtime, which draws them over the
    // target; in-game toggles are polled back and applied here.
    bool overlayArmed = false;
    double overlayNextSync = 0.0;
    std::unordered_set<uint32_t> runtimePids;

    std::vector<hx::Cheat> cheats;
    std::string trainerTarget;       // loaded table identity, independent of the current attachment
    char trainerFile[300] = "cheats.hexforge";   // bare name (next to the tool) or a full path
    char trainerTitle[64] = "My Trainer";
    char trainerGithub[160] = "https://github.com/SpectralZero/HexForge";
    char trainerDiscord[160] = "";
    char trainerAuthor[64] = "SpectralZero";
    char trainerVersion[24] = "1.0";
    char trainerUpdateUrl[192] = "";
    char trainerImage[300] = "";   // path to a cover image (png/jpg) to embed
    std::string exportStatus;
    // Trainer file/export feedback: the last action, whether it failed, and the
    // absolute path it touched (shown as a persistent status line + Reveal).
    std::string trainerStatus;
    bool trainerStatusError = false;
    std::wstring trainerLastPath;
    bool hotkeysDirty = false;
    char trainerAddrEdit[32] = "";   // hex address buffer for the Address edit popup
    char trainerSearch[96] = "";     // filter rows by Name/Address substring
    int trainerSortCol = -1;         // -1 none, 0 Health, 1 Name, 2 Address, 3 Type
    bool trainerSortAsc = true;
    bool trainerGroupByCategory = false;
    std::unordered_set<size_t> trainerSelected;
    int trainerLastSelected = -1;
    std::vector<std::vector<hx::Cheat>> trainerUndo; // Ctrl+Z row edit/delete history (cap 16)
    // Export preparation modal state (Area 4.2)
    bool trainerExportModalOpen = false;
    std::wstring trainerExportChosenPath;
    bool trainerExportIncludeLua = true;
    bool trainerExportIncludeValue = true;
    bool trainerExportIncludeCode = true;
    bool trainerExportEmbedTheme = true;
    bool trainerExportEmbedLayout = true;
    bool trainerExportEmbedVersion = true;
    // CT import summary modal (Area 4.9 / ADR-065 / ADR-066)
    bool ctSummaryModalOpen = false;
    std::string ctSummaryText;
    // ADR-066: background live batch validator for extracted AOB blueprints
    std::thread ctValThread;
    std::atomic<bool> ctValBusy{false};
    std::atomic<bool> ctValCancel{false};
    std::atomic<bool> ctValDone{false};
    std::atomic<float> ctValProgress{0.0f};
    std::mutex ctValMtx;
    struct CtValOutcome {
        size_t index = 0;
        int status = 0;
        uint64_t addr = 0;
        size_t matchCount = 0;
        std::string modOff;
    };
    std::vector<CtValOutcome> ctValPending;
    // ADR-066: +Capture Ptr register-picker modal (Zydis base-reg auto-detect)
    bool ctCapModalOpen = false;
    size_t ctCapBpIdx = 0;
    int ctCapRegIdx = 0; // 0=rax, 1=rcx, 2=rdx, 3=r8, 4=r9
    char ctCapSym[64] = "";
    char ctCapInstText[128] = "";
    bool trainerThemePromptOpen = false;
    hx::ThemeId trainerLoadedTheme = hx::ThemeId::Obsidian;
    bool gotoTrainer = false;   // ask the UI to switch to the Trainer tab
    const char* pendingTab = nullptr;   // request the tab bar to switch tabs

    // ── Function call tracer (ADR-034) ─────────────────────────────────────
    char traceAddr[160] = "";
    int traceMaxCalls = 0;          // 0 = unlimited
    bool traceRunning = false;
    std::string traceLabel;
    std::string traceStatus = "enter a function address or module+offset";
    std::string traceJson;
    std::string traceJsonPath;
    std::string traceLastPath;      // last saved trace JSON (persists past Clear)
    int traceRecorded = 0;

    // ── Entity clustering from a seed (ADR-033) ────────────────────────────
    char clusterSeed[32] = "";
    char clusterObjectSize[16] = "80";     // hex bytes
    char clusterSetValue[32] = "";
    int clusterSetType = 2;                // ScanType index
    float clusterMinScore = 0.8f;
    hx::ClusterResult clusterResult;
    std::string clusterStatus = "enter a seed address or use Find Writes -> Cluster [rcx]";
    std::thread clusterThread;
    std::atomic<bool> clusterBusy{false};
    std::atomic<bool> clusterCancel{false};
    std::atomic<bool> clusterDone{false};
    std::mutex clusterMtx;
    hx::ClusterResult clusterPending;
    std::string clusterPendingStatus;
    bool clusterPendingError = false;
    std::vector<bool> clusterFrozen;
    std::vector<uint8_t> clusterFieldEnabled;
    int clusterFieldOffsetIdx = 0;         // 0 = base (+0x0), 1..N = sampled field index + 1

    // ── Cheat health + versioning (ADR-032) ────────────────────────────────
    std::vector<hx::CheatHealthReport> healthReports;
    bool healthValidated = false;
    bool healthBuildChanged = false;
    uint32_t healthRecordedStamp = 0;
    uint32_t healthLiveStamp = 0;
    std::unordered_set<size_t> healthDismissed;
    std::unordered_set<size_t> healthDisabled;

    // ── Snapshots + semantic diff (ADR-031) ────────────────────────────────
    // Read-only capture is done on a worker; snapshots persist as binary files
    // under %LOCALAPPDATA%\HexForge\snapshots\ and the list is loaded at startup.
    std::vector<hx::SnapshotFileInfo> snapshotFiles;
    int snapshotSelected = -1;
    int snapshotCompareA = -1;
    int snapshotCompareB = -1;
    int snapshotScope = 0;           // 0 process, 1 module, 2 writable, 3 range
    char snapshotModule[128] = "";
    char snapshotRangeBase[32] = "";
    char snapshotRangeSize[32] = "";
    char snapshotName[96] = "";
    char snapshotRename[96] = "";
    char snapshotLabelBase[32] = "";  // object base for StructLayout field labels
    bool snapshotUseLayoutLabels = true;
    size_t snapshotCapMb = hx::recommended_snapshot_cap_bytes(hx::host_memory_info().totalBytes) / (1024u * 1024u);
    bool snapshotCapConfirmOpen = false;
    int snapshotCapPendingMb = 0;
    int traceRingCap = 16384;        // 4096..65536 (ADR-037)
    int scanCapMillions = 0;         // 0 = Auto (RAM-aware), 1..96M (ADR-037)
    std::vector<hx::SnapshotChange> snapshotChanges;
    hx::SnapshotFilter snapshotFilter;
    int snapshotSort = 0;            // 0 address, 1 module+offset, 2 byte count, 3 group
    int snapshotDiffDisplayMode = 0; // 0 Auto, 1 Hex, 2 Int, 3 Float
    std::string snapshotStatus = "no snapshot captured yet";
    bool snapshotDiffReady = false;
    std::thread snapshotThread;
    std::atomic<bool> snapshotBusy{false};
    std::atomic<bool> snapshotCancel{false};
    std::atomic<float> snapshotProgress{0.0f};
    std::atomic<bool> snapshotDone{false};
    std::mutex snapshotMtx;
    std::vector<hx::SnapshotChange> snapshotPendingChanges;
    std::string snapshotPendingStatus;
    bool snapshotPendingStatusError = false;
    bool snapshotPendingIsDiff = false;
    std::wstring snapshotPendingPath;   // saved capture path for "loaded" marker
    std::wstring snapshotLoadedPath;
    hx::Snapshot snapshotLoaded;        // snapshot currently held in memory
    hx::Snapshot snapshotPendingLoaded; // worker result for Load
    bool snapshotPendingIsLoad = false;
    bool snapshotRefreshList = true;
    bool snapshotHasLastOptions = false;
    hx::SnapshotCaptureOptions snapshotLastOptions;

    // ── .hxproj session workspace (ADR-051) ────────────────────────────────
    std::wstring projectPath;
    std::wstring projectXrefPath;      // canonical .hxx routed while project active
    std::wstring projectStructPath;    // last saved/loaded struct .hxs path
    std::string projectTargetExe;      // canonical exe name owned by active project
    char projectNote[4096] = "";
    std::wstring projectPendingPath;
    hx::ProjectDoc projectPendingDoc;
    bool projectConfirmOpen = false;
    bool projectThemePromptOpen = false;
    hx::ThemeId projectLoadedTheme = hx::ThemeId::Obsidian;
    std::string projectBuildNotice;
    std::wstring projectCliPath;       // optional --project <path> argument

    // ── Find Writes -> Promote to Trainer modal (ADR-063) ──────────────────
    uint64_t promoteRip = 0;
    int promoteInstLen = 0;
    std::string promoteAob;
    std::string promoteModOff;
    int promoteRecipe = 0;             // 0 AOB NOP, 1 Lua Multiplier, 2 Lua Capture Ptr
    char promoteLabel[48] = "";
    char promoteParam[32] = "";
    char promoteValue[32] = "";
    char promoteNote[128] = "";
    bool promoteOpenReq = false;

    std::vector<std::string> log;
    char logFilter[96] = "";

    // Defined in app.cpp: they touch app.cpp-local helpers (log_line, lower, w2u).
    void addlog(const std::string& s);
    void refreshProcs();
};
