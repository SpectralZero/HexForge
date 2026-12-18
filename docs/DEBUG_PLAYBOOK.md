# Debug Playbook

Symptom -> likely cause -> first check -> exact command. Use this instead of
guessing. Record the host condition when a result looks environment-dependent.

## First five minutes

```powershell
git status --short
git log --oneline -5
$env:VCPKG_ROOT = "C:\path\to\vcpkg"
cmake --build build --config Debug --parallel
```

- Read `hexforge.log` (Studio) or `umf.log` (runtime) around the event.
- Look for a `hexforge-crash.dmp` next to the executable, or a timestamped crash
  directory under `build/` from the heavy gate.
- Confirm which binary is stale: the Studio, the runtime DLL, or the trainer
  template. Rebuilding only one of them produces misleading results.

## Symptom table

| Symptom | Most likely cause | First check | Command / test |
|---|---|---|---|
| Target dies with `STATUS_SINGLE_STEP` during or just after Find Writes | Queued owned `#DB` delivered after detach (Windows debug-API window; LLVM PR #115712). See ADR-004/012. | Did it happen only on the Find Writes path? Was the host loaded? | `$env:HX_DEBUG_DETACH_DUMP=1; .\build\Debug\hexforge_debugger_native_test.exe` |
| Find Writes shows registers but no stack words | The optional remote stack read failed, or the hit came from a model without `read_process` | Is RSP mapped and readable? | `.\build\Debug\hexforge_debugger_native_test.exe` |
| Detach hangs or shows a recovery-pending state | A thread did not drain, or a restore write failed | `DebugControllerStatus` counters in the log; `recoveryID` | `$env:HX_DATA_TEST_ONLY="controller"; .\build\Debug\hexforge_data_test.exe` |
| Want to test the detach barrier | Barrier enabled for diagnosis only; it is not a fix | Barrier changes the rate, not the class | `$env:HX_DETACH_BARRIER=1; .\build\Debug\hexforge_controller_test.exe` |
| Want to disable the pre-detach flush | Isolating the flush from another failure | Flush is on unless this is set | `$env:HX_NO_DETACH_FLUSH=1; .\build\Debug\hexforge_controller_test.exe` |
| Lua crash or use-after-free on hot reload | Old state still executing a callback while the new state is installed | Does it reproduce without reload? Any callback that blocks? | `$env:UMF_TEST_ONLY="lua_reload"; .\build\Debug\umf_test.exe` |
| Lua hook fires once then stops | Stale slot generation, hook released, or original bytes restored | Hook count and last generation in the Runtime tab/log | `$env:UMF_TEST_ONLY="lua_hook"; .\build\Debug\umf_test.exe` |
| Long Lua script runs only its first part | Truncated request line or code buffer | Request size vs `UMF_IPC_LINE_MAX` (1 MiB) | `$env:UMF_TEST_ONLY="ipc"; .\build\Debug\umf_test.exe` |
| Studio reports an IPC timeout but the runtime is alive | Response larger than 64 KiB, or a long chunk still running | Runtime log; response size | `$env:UMF_TEST_ONLY="ipc"; .\build\Debug\umf_test.exe` |
| Scan returns 0 on a value that is visible | Wrong type/width, module scope mismatch, value copied, or scan cap | Scan in the whole process first; check the cap banner | `$env:HX_DATA_TEST_ONLY="core"; .\build\Debug\hexforge_data_test.exe`; `.\build\Debug\hexforge_scan_bench.exe` |
| Scan returns millions of candidates | Unknown scan over a huge image, float noise | Narrow by module or writable scope; use changed/increased | `$env:HX_DATA_TEST_ONLY="core"; .\build\Debug\hexforge_data_test.exe` |
| Hook installs but behavior never changes | Hook is observational (ADR-003), or the site is bypassed | Is the callback running? Is the value written elsewhere? | `$env:UMF_TEST_ONLY="lua_hook"; .\build\Debug\umf_test.exe` |
| Hook install fails | No near trampoline, target bytes changed, or XFG | Trampoline pool errors; near-allocation alignment (ADR-014) | `$env:UMF_TEST_ONLY="trampoline_pool"; .\build\Debug\umf_test.exe` |
| Cave body refused: flags/calls/branches | The default policy admits the proven leaf body; a wider body needs the Expert acknowledgement (ADR-025) | Re-read the refusal. Structural refusals (stack, RIP-relative, wrong continuation) cannot be bypassed. | `$env:HX_CAVE_DIAG=1`; Auto Asm -> Check |
| Cave allocation refused | No executable region within reach, granularity alignment, ownership conflict | Error text; address range of the site | `$env:HX_ASM_DIAG=1`; `.\build\Debug\hexforge_data_test.exe` |
| Patch refused: origin not patchable | Address is outside a certified PE image or in an uncertified mapping | Use module+RVA, not a private address | `.\build\Debug\hexforge_patch_admission_test.exe` |
| Patch refused: original bytes changed | Another writer or a stale site | Re-resolve the AOB; do not reuse an old address | `.\build\Debug\hexforge_patch_admission_test.exe` |
| Undo fails | A byte restore or cave release could not be proven | Keep the recovery state; do not force a second write | `.\build\Debug\hexforge_data_test.exe` |
| Golden header mismatch | Generator output changed, or CRLF checkout | Diff the header; LF is forced in `.gitattributes` | `$env:HX_WRITE_GOLDEN=1; .\build\Debug\hexforge_data_test.exe` then review the diff |
| Lua allocator OOM | Script exceeds the 64 MiB budget | Bytes in use vs limit; large tables or scans | `$env:UMF_TEST_ONLY="lua_hook"; .\build\Debug\umf_test.exe` |
| `0xC00000FD` in a deep Studio path | Large stack object or deep call chain | Does `hexforge_ui_stack_test` pass? | `.\build\Debug\hexforge_ui_stack_test.exe` |
| CI red on a clean runner | Configure, applocal race, or missing staged DLL | The failing step names the missing file | `cmake --preset x64-release -DVCPKG_APPLOCAL_DEPS=OFF; cmake --build build --config RelWithDebInfo --parallel` |
| Native suite flaky | Thread/debug scheduling on the host | Repeat and record load | `$env:HX_DATA_TEST_ONLY="native"; .\build\Debug\hexforge_data_test.exe` |
| Debug suite passes, release fails | Different configuration, not a different code path | Never mix configurations in one claim | `.\tests\run_heavy.ps1 -Config RelWithDebInfo -Build -Iterations 1` |
| `LNK2038` runtime mismatch building `umf_runtime` or `hexforge_trainer` | A static vcpkg library in `build/vcpkg_static_installed/x64-windows-static` was built `/MD` instead of `/MT`/`/MTd` (ADR-035; verified static tree has zero `/MD` libs) | Inspect `dumpbin /directives` on the offending `.lib` and confirm `HF_STATIC_VCPKG_DIR` points at `x64-windows-static` | `dumpbin /directives build\vcpkg_static_installed\x64-windows-static\lib\Zydis.lib` |
| Exported trainer fails to extract or inject embedded runtime | `%TEMP%` permission/lock error, target blocks injection/RWX, or `\\.\pipe\umf-studio-<pid>` did not open within the bounded 8 s wait (ADR-035) | Check runner status bar and `rtError` tooltip, verify `%TEMP%\hexforge-runtime-<hash>.dll` hash/permissions and target architecture (x64) | `$env:HX_DATA_TEST_ONLY="core"; .\build\Debug\hexforge_data_test.exe`; `.\build\Debug\hexforge_injection_test.exe` |

## Environment switches

| Variable | Effect |
|---|---|
| `UMF_TEST_ONLY` | Run one runtime suite (`lua_hook`, `lua_reload`, `ipc`, `hook_inline`, `trampoline_pool`, `asm`, ...). |
| `HX_DATA_TEST_ONLY` | `core`, `controller`, `native`, `all`. |
| `HX_DATA_TEST_QUIET` | `1` prints only failures and the final count. |
| `HX_DEBUG_DETACH_DUMP` | Verbose debugger detach diagnostics in the controller. |
| `HX_DETACH_BARRIER` | Enables the experimental detach barrier (diagnosis only). |
| `HX_NO_DETACH_FLUSH` | Disables the pre-detach flush (diagnosis only). |
| `HX_FIXTURE_STEP_TRACE` | Vectored step trace in the debugger fixture. |
| `HX_ASM_DIAG` | Extra Auto Asm diagnostics on failure. |
| `HX_CAVE_DIAG` | Print each decoded cave-body instruction and its effect flags. |
| `HX_WRITE_GOLDEN` | Regenerate the golden struct header; review the diff before committing. |

## Known build warnings

- `LNK4098` `MSVCRTD` conflict on `hexforge_tool.vcxproj` in `RelWithDebInfo` — benign; `dumpbin /dependents` confirms Release CRT DLLs only.

## Reproduce before fixing

A fix without a failing test is a guess. For every symptom above, the command
column names the suite that must fail first. Add the new case to that suite, or
to the closest one, and map it in `docs/TEST_MAP.md`.
