cmake_minimum_required(VERSION 3.25)
project(UMF VERSION 2.7.0 LANGUAGES C CXX)

# ── Standards ──
set(CMAKE_C_STANDARD 17)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# ── Windows-specific ──
if(NOT WIN32)
    message(FATAL_ERROR "UMF is Windows-only")
endif()
add_definitions(-DUNICODE -D_UNICODE -DWIN32_LEAN_AND_MEAN -DNOMINMAX)

# ── Dependencies (vcpkg) ──
find_package(Zydis CONFIG REQUIRED)
find_package(Lua REQUIRED)
find_package(imgui CONFIG REQUIRED)

# ── Static dependency set for the injected runtime and the exported trainer
#    (ADR-035). The Studio and the test binaries stay on the dynamic vcpkg tree
#    so their existing deployment and test contracts are unchanged.
set(HF_STATIC_VCPKG_DIR "${CMAKE_BINARY_DIR}/vcpkg_static_installed/x64-windows-static"
    CACHE PATH "Static vcpkg tree (x64-windows-static) used by umf_runtime and hexforge_trainer")
if(NOT EXISTS "${HF_STATIC_VCPKG_DIR}/include/lua.h" AND
   EXISTS "${CMAKE_BINARY_DIR}/vcpkg_installed/x64-windows-static/include/lua.h")
    set(HF_STATIC_VCPKG_DIR "${CMAKE_BINARY_DIR}/vcpkg_installed/x64-windows-static")
endif()

set(HF_STATIC_DEPS_AVAILABLE FALSE)
if(EXISTS "${HF_STATIC_VCPKG_DIR}/include/lua.h" AND
   EXISTS "${HF_STATIC_VCPKG_DIR}/include/imgui.h" AND
   EXISTS "${HF_STATIC_VCPKG_DIR}/include/Zydis/Zydis.h" AND
   EXISTS "${HF_STATIC_VCPKG_DIR}/lib/Zydis.lib" AND
   EXISTS "${HF_STATIC_VCPKG_DIR}/debug/lib/Zydis.lib" AND
   EXISTS "${HF_STATIC_VCPKG_DIR}/lib/lua.lib" AND
   EXISTS "${HF_STATIC_VCPKG_DIR}/debug/lib/lua.lib" AND
   EXISTS "${HF_STATIC_VCPKG_DIR}/lib/imgui.lib" AND
   EXISTS "${HF_STATIC_VCPKG_DIR}/debug/lib/imguid.lib" AND
   EXISTS "${HF_STATIC_VCPKG_DIR}/lib/Zycore.lib" AND
   EXISTS "${HF_STATIC_VCPKG_DIR}/debug/lib/Zycore.lib")
    set(HF_STATIC_DEPS_AVAILABLE TRUE)
endif()

if(HF_STATIC_DEPS_AVAILABLE)
    add_library(hf_static_zycore STATIC IMPORTED GLOBAL)
    set_target_properties(hf_static_zycore PROPERTIES
        IMPORTED_CONFIGURATIONS "Debug;Release"
        IMPORTED_LOCATION_DEBUG "${HF_STATIC_VCPKG_DIR}/debug/lib/Zycore.lib"
        IMPORTED_LOCATION_RELEASE "${HF_STATIC_VCPKG_DIR}/lib/Zycore.lib"
        MAP_IMPORTED_CONFIG_RELWITHDEBINFO Release
        MAP_IMPORTED_CONFIG_MINSIZEREL Release
        INTERFACE_COMPILE_DEFINITIONS "ZYCORE_STATIC_BUILD"
        INTERFACE_INCLUDE_DIRECTORIES "${HF_STATIC_VCPKG_DIR}/include")

    add_library(hf_static_zydis STATIC IMPORTED GLOBAL)
    set_target_properties(hf_static_zydis PROPERTIES
        IMPORTED_CONFIGURATIONS "Debug;Release"
        IMPORTED_LOCATION_DEBUG "${HF_STATIC_VCPKG_DIR}/debug/lib/Zydis.lib"
        IMPORTED_LOCATION_RELEASE "${HF_STATIC_VCPKG_DIR}/lib/Zydis.lib"
        MAP_IMPORTED_CONFIG_RELWITHDEBINFO Release
        MAP_IMPORTED_CONFIG_MINSIZEREL Release
        INTERFACE_COMPILE_DEFINITIONS "ZYDIS_STATIC_BUILD"
        INTERFACE_INCLUDE_DIRECTORIES "${HF_STATIC_VCPKG_DIR}/include"
        INTERFACE_LINK_LIBRARIES "hf_static_zycore")

    add_library(hf_static_lua STATIC IMPORTED GLOBAL)
    set_target_properties(hf_static_lua PROPERTIES
        IMPORTED_CONFIGURATIONS "Debug;Release"
        IMPORTED_LOCATION_DEBUG "${HF_STATIC_VCPKG_DIR}/debug/lib/lua.lib"
        IMPORTED_LOCATION_RELEASE "${HF_STATIC_VCPKG_DIR}/lib/lua.lib"
        MAP_IMPORTED_CONFIG_RELWITHDEBINFO Release
        MAP_IMPORTED_CONFIG_MINSIZEREL Release
        INTERFACE_INCLUDE_DIRECTORIES "${HF_STATIC_VCPKG_DIR}/include")

    add_library(hf_static_imgui STATIC IMPORTED GLOBAL)
    set_target_properties(hf_static_imgui PROPERTIES
        IMPORTED_CONFIGURATIONS "Debug;Release"
        IMPORTED_LOCATION_DEBUG "${HF_STATIC_VCPKG_DIR}/debug/lib/imguid.lib"
        IMPORTED_LOCATION_RELEASE "${HF_STATIC_VCPKG_DIR}/lib/imgui.lib"
        MAP_IMPORTED_CONFIG_RELWITHDEBINFO Release
        MAP_IMPORTED_CONFIG_MINSIZEREL Release
        INTERFACE_COMPILE_FEATURES "cxx_std_11"
        INTERFACE_INCLUDE_DIRECTORIES "${HF_STATIC_VCPKG_DIR}/include")

    set(HF_RUNTIME_ZYDIS hf_static_zydis)
    set(HF_RUNTIME_LUA hf_static_lua)
    set(HF_RUNTIME_IMGUI hf_static_imgui)
    set(HF_RUNTIME_INCLUDE_DIRS "${HF_STATIC_VCPKG_DIR}/include")
else()
    message(WARNING "static vcpkg tree not found at ${HF_STATIC_VCPKG_DIR}; "
                    "umf_runtime and hexforge_trainer fall back to the dynamic dependencies")
    set(HF_RUNTIME_ZYDIS Zydis::Zydis)
    set(HF_RUNTIME_LUA ${LUA_LIBRARIES})
    set(HF_RUNTIME_IMGUI imgui::imgui)
    set(HF_RUNTIME_INCLUDE_DIRS ${LUA_INCLUDE_DIR})
endif()


add_library(umf_runtime SHARED
    # Util
    src/util/umf_log.c
    src/util/umf_platform.c
    src/util/umf_launch.c
    src/util/umf_crash.c
    src/util/umf_arch.c

    # Mitigations
    src/mitigations/umf_mitigations.c

    # Core hooks (prepare/apply engine + Zydis relocator)
    src/core/hooks/umf_trampoline_pool.c
    src/core/hooks/umf_trampoline_builder.c
    src/core/hooks/umf_unwind.c
    src/core/hooks/umf_hook_registry.c
    src/core/hooks/umf_hook_batch.c
    src/core/hooks/umf_thread_freezer.c
    src/core/hooks/umf_dll_watchdog.c
    src/core/hooks/umf_iat.c
    src/core/hooks/umf_vtable.c
    src/core/hooks/umf_eat.c
    src/core/hooks/umf_hwbp.c
    src/core/hooks/umf_veh_watch.c
    src/core/hooks/umf_xfg.c

    # Hook profiler (additive instrumentation)
    src/core/hooks/umf_profiler.c

    # Function call tracer (ADR-034)
    src/core/hooks/umf_trace.c

    # Sandbox
    src/sandbox/umf_lua_sandbox.c
    src/sandbox/umf_lua_hook.c
    src/sandbox/umf_lua_reload.c

    # Mods
    src/mods/umf_manifest.c
    src/mods/umf_mod_loader.c

    # Overlay (C++ / Dear ImGui DX11)
    src/overlay/umf_overlay_dx11.cpp
    src/overlay/umf_overlay_dx12.cpp

    # Overlay (GDI layered-window fallback)
    src/overlay/umf_overlay_gdi.c
    src/overlay/umf_overlay_model.c

    # Memory tools
    src/mem/umf_aob.c
    src/mem/umf_mem.c
    src/mem/umf_scan.c
    src/mem/umf_ct.c
    src/mem/umf_asm.c

    # IPC (Studio transport)
    src/ipc/umf_ipc.c

    # Discovery (RTTI/vtable scanner + symbol resolver)
    src/discovery/umf_discovery.c

    # Proxy / forwarder DLL generator
    src/proxy/umf_proxy.c

    # Entry point
    src/umf_init.c
)

target_include_directories(umf_runtime PRIVATE
    ${CMAKE_SOURCE_DIR}/include
    ${HF_RUNTIME_INCLUDE_DIRS}
)

target_link_libraries(umf_runtime PRIVATE
    ${HF_RUNTIME_ZYDIS}
    ${HF_RUNTIME_LUA}
    ${HF_RUNTIME_IMGUI}
    d3d11 dxgi
    ntdll          # NtQuerySystemInformation
    dbghelp        # Symbol resolution (future)
)

# Link Windows libs
target_link_libraries(umf_runtime PRIVATE
    kernel32 user32 advapi32 psapi gdi32
)

if(MSVC AND HF_STATIC_DEPS_AVAILABLE)
    set_property(TARGET umf_runtime PROPERTY MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
    target_link_options(umf_runtime PRIVATE /NODEFAULTLIB:MSVCRT /NODEFAULTLIB:MSVCRTD)
endif()

# Export the UMF API
target_compile_definitions(umf_runtime PRIVATE UMF_EXPORTS)

# Make umf_runtime self-sufficient when injected into another process: copy the
# C runtime DLLs (including the Debug CRT) next to it, so the target can resolve
# them via the tool directory we add to its DLL search path at inject time.
set(CMAKE_INSTALL_DEBUG_LIBRARIES ON)
set(CMAKE_INSTALL_UCRT_LIBRARIES ON)
set(CMAKE_INSTALL_SYSTEM_RUNTIME_LIBS_SKIP ON)
include(InstallRequiredSystemLibraries)
foreach(_crt ${CMAKE_INSTALL_SYSTEM_RUNTIME_LIBS})
    add_custom_command(TARGET umf_runtime POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different "${_crt}" "$<TARGET_FILE_DIR:umf_runtime>"
        VERBATIM)
endforeach()

# ── Test Harness (standalone exe for unit testing) ──
add_executable(umf_test
    tests/test_main.c
    tests/test_mitigations.c
    tests/test_trampoline_pool.c
    tests/test_log.c
    tests/test_hook_inline.c
    tests/test_hook_races.c
    tests/test_dll_watchdog.c
    tests/test_iat.c
    tests/test_vtable.c
    tests/test_eat.c
    tests/test_hwbp.c
    tests/test_mod_loader.c
    tests/test_lua_hook.c
    tests/test_xfg.c
    tests/test_overlay_dx11.cpp
    tests/test_overlay_dx12.cpp
    tests/test_aob.c
    tests/test_mem.c
    tests/test_ipc.c
    tests/test_scan.c
    tests/test_ct.c
    tests/test_manifest.c
    tests/test_launch.c
    tests/test_discovery.cpp
    tests/test_proxy.c
    tests/test_gdi_overlay.c
    tests/test_crash.c
    tests/test_lua_reload.c
    tests/test_profiler.c
    tests/test_arch.c
    tests/test_asm.c
    tests/test_trace.cpp
    src/mem/umf_asm.c
)

target_include_directories(umf_test PRIVATE
    ${CMAKE_SOURCE_DIR}/include
    ${CMAKE_SOURCE_DIR}/tests
    ${LUA_INCLUDE_DIR}
)

target_link_libraries(umf_test PRIVATE umf_runtime ${LUA_LIBRARIES} d3d11 dxgi Zydis::Zydis)

# ── Test plugin DLL (loaded + unloaded by the watchdog test) ──
add_library(umf_test_plugin SHARED tests/plugin/test_plugin.c)
add_dependencies(umf_test umf_test_plugin)

# ── Native test mod DLL (loaded by the mod-loader test) ──
add_library(umf_test_mod_native SHARED tests/mod_native/native_mod.c)
target_include_directories(umf_test_mod_native PRIVATE ${CMAKE_SOURCE_DIR}/include)
target_link_libraries(umf_test_mod_native PRIVATE umf_runtime)
add_dependencies(umf_test umf_test_mod_native)

# ── Launcher (elevated injector front-end; requests UAC at run time) ──
add_executable(umf_launcher WIN32 src/launcher/umf_launcher.c)
target_include_directories(umf_launcher PRIVATE ${CMAKE_SOURCE_DIR}/include)
target_link_libraries(umf_launcher PRIVATE umf_runtime legacy_stdio_definitions)
if(MSVC)
    target_link_options(umf_launcher PRIVATE
        "/MANIFESTUAC:level='requireAdministrator' uiAccess='false'")
endif()
add_dependencies(umf_launcher umf_runtime)

# ── Sample self-host (brings the runtime + IPC up in-process for Studio) ──
add_executable(umf_host samples/umf_host/umf_host.c)
target_include_directories(umf_host PRIVATE ${CMAKE_SOURCE_DIR}/include)
target_link_libraries(umf_host PRIVATE umf_runtime)
add_dependencies(umf_host umf_runtime)

# ── Hexforge native tool (Win32 + Dear ImGui + D3D11): external memory + injection ──
enable_language(ASM_MASM)
set_source_files_properties(tests/patch_fixture.asm PROPERTIES
    VS_SETTINGS "ObjectFileName=$(IntDir)patch_fixture.asm.obj"
)
add_executable(hexforge_patch_fixture
    tests/patch_fixture.cpp
    tests/patch_fixture.asm
)
if(MSVC)
    target_link_options(hexforge_patch_fixture PRIVATE /INCREMENTAL:NO)
endif()

add_executable(hexforge_tool WIN32
    tool/app.cpp
    tool/app_selftest.cpp
    tool/ptrmap_io.cpp
    tool/update_check.cpp
    tool/aob_migrator.cpp
    tool/region_timeline.cpp
    tool/entity_split.cpp
    tool/app_patch.cpp
    tool/app_ipc.cpp
    tool/app_utils.cpp
    tool/app_worker.cpp
    tool/ui_help.cpp
    tool/ui_memorymap.cpp
    tool/ui_modules.cpp
    tool/ui_watch.cpp
    tool/ui_log.cpp
    tool/ui_settings.cpp
    tool/ui_struct.cpp
    tool/ui_snapshot.cpp
    tool/ui_health.cpp
    tool/ui_cluster.cpp
    tool/ui_trace.cpp
    tool/ui_disasm.cpp
    tool/ui_autoasm.cpp
    tool/code_editor.cpp
    tool/ui_scanner.cpp
    tool/ui_runtime.cpp
    tool/ui_trainer.cpp
    tool/backend.cpp
    tool/debug_controller.cpp
    tool/trainer.cpp
    tool/struct_codegen.cpp
    tool/xref_index.cpp
    tool/signature.cpp
    tool/recipe.cpp
    tool/ct_import.cpp
    tool/lua_text.cpp
    tool/trainer_layout.cpp
    tool/mod_packager.cpp
    tool/string_replace.cpp
    tool/ct_tree.cpp
    tool/hook_expr.cpp
    tool/timer_scale.cpp
    tool/snapshot.cpp
    tool/cheat_health.cpp
    tool/cluster.cpp
    tool/pe_target.cpp
    tool/symbol_store.cpp
    tool/call_graph.cpp
    tool/re_workflows.cpp
    tool/project.cpp
    tool/embedded_runtime.cpp
    src/overlay/umf_overlay_model.c
    tests/test_trainer.cpp
    tool/update_check.cpp
    tool/aob_migrator.cpp
    tool/region_timeline.cpp
    tool/entity_split.cpp
    tests/test_backend.cpp
    tests/test_debug_controller.cpp
    tests/test_debugger_native.cpp
    tests/test_struct_codegen.cpp
    tests/test_xref_index.cpp
    tests/test_signature.cpp
    tests/test_ct_import.cpp
    tests/test_lua_text.cpp
    tests/test_trainer_layout.cpp
    tests/test_overlay_model.cpp
    tests/test_snapshot.cpp
    tool/ipc.cpp
    tool/autoasm.cpp
    tool/code_effects.cpp
    tool/patch_admission.cpp
    tool/theme.cpp
    tool/fonts.cpp
    src/mem/umf_asm.c
    tool/hexforge.rc
)
target_include_directories(hexforge_tool PRIVATE ${CMAKE_SOURCE_DIR}/include)
target_link_libraries(hexforge_tool PRIVATE
    imgui::imgui
    Zydis::Zydis
    d3d11 dxgi d3dcompiler
    user32 gdi32 advapi32 dbghelp imagehlp comdlg32 winhttp shell32
)
if(MSVC)
    target_link_options(hexforge_tool PRIVATE
        "/MANIFESTUAC:level='requireAdministrator' uiAccess='false'")
endif()
# The shared font loader resolves assets/fonts next to the running exe.
add_custom_command(TARGET hexforge_tool POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_directory
            ${CMAKE_SOURCE_DIR}/assets $<TARGET_FILE_DIR:hexforge_tool>/assets)

# ── Hexforge standalone trainer runner: becomes the exported trainer .exe ──
# The main tool copies this exe and appends a cheat table as an overlay, so one
# prebuilt runner can serve as any game's shareable single-file trainer.
# RCDATA resources are generated for the trainer only (ADR-035): the runtime DLL
# and the bundled fonts/OFL texts are embedded so an exported trainer needs no
# sibling files. The Studio stays on tool/hexforge.rc (icon only).
set(HF_TRAINER_RES_RC "${CMAKE_CURRENT_BINARY_DIR}/hexforge_trainer_resources_$<CONFIG>.rc")
file(GENERATE OUTPUT "${HF_TRAINER_RES_RC}" CONTENT
"101 ICON \"${CMAKE_SOURCE_DIR}/tool/hexforge.ico\"
201 RCDATA \"$<TARGET_FILE:umf_runtime>\"
202 RCDATA \"${CMAKE_SOURCE_DIR}/assets/fonts/Inter-Regular.ttf\"
203 RCDATA \"${CMAKE_SOURCE_DIR}/assets/fonts/JetBrainsMono-Regular.ttf\"
204 RCDATA \"${CMAKE_SOURCE_DIR}/assets/fonts/Inter-OFL.txt\"
205 RCDATA \"${CMAKE_SOURCE_DIR}/assets/fonts/JetBrainsMono-OFL.txt\"
")
set_source_files_properties("${HF_TRAINER_RES_RC}" PROPERTIES
    OBJECT_DEPENDS "$<TARGET_FILE:umf_runtime>"
    GENERATED TRUE)

add_executable(hexforge_trainer WIN32
    tool/trainer_runner.cpp
    tool/update_check.cpp
    tool/aob_migrator.cpp
    tool/region_timeline.cpp
    tool/entity_split.cpp
    tool/backend.cpp
    tool/debug_controller.cpp
    tool/trainer.cpp
    tool/struct_codegen.cpp
    tool/xref_index.cpp
    tool/signature.cpp
    tool/recipe.cpp
    tool/ct_import.cpp
    tool/lua_text.cpp
    tool/trainer_layout.cpp
    tool/autoasm.cpp
    tool/code_effects.cpp
    tool/theme.cpp
    tool/fonts.cpp
    tool/snapshot.cpp
    tool/cheat_health.cpp
    tool/cluster.cpp
    tool/embedded_runtime.cpp
    tool/ipc.cpp
    src/mem/umf_asm.c
)
target_sources(hexforge_trainer PRIVATE "${HF_TRAINER_RES_RC}")
add_dependencies(hexforge_trainer umf_runtime)
target_include_directories(hexforge_trainer PRIVATE
    ${CMAKE_SOURCE_DIR}/include
    ${HF_RUNTIME_INCLUDE_DIRS}
)
target_link_libraries(hexforge_trainer PRIVATE
    ${HF_RUNTIME_IMGUI}
    d3d11 dxgi d3dcompiler
    user32 gdi32 advapi32
    windowscodecs ole32 shell32 winhttp
    ${HF_RUNTIME_ZYDIS}
)
if(MSVC AND HF_STATIC_DEPS_AVAILABLE)
    set_property(TARGET hexforge_trainer PROPERTY MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
    target_link_options(hexforge_trainer PRIVATE /NODEFAULTLIB:MSVCRT /NODEFAULTLIB:MSVCRTD)
endif()
if(MSVC)
    target_link_options(hexforge_trainer PRIVATE
        "/MANIFESTUAC:level='requireAdministrator' uiAccess='false'")
endif()
# Exported trainers keep the same assets/fonts layout next to their exe.
add_custom_command(TARGET hexforge_trainer POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_directory
            ${CMAKE_SOURCE_DIR}/assets $<TARGET_FILE_DIR:hexforge_trainer>/assets)
add_dependencies(hexforge_tool hexforge_trainer hexforge_patch_fixture)

# Shared data regressions also run headlessly against the test process itself.
# The product's elevated GUI/selftest remains a separate integration gate.
add_executable(hexforge_data_test
    tests/test_trainer.cpp
    tool/update_check.cpp
    tool/aob_migrator.cpp
    tool/region_timeline.cpp
    tool/entity_split.cpp
    tests/test_backend.cpp
    tests/test_debug_controller.cpp
    tests/test_debugger_native.cpp
    tests/test_struct_codegen.cpp
    tests/test_xref_index.cpp
    tests/test_signature.cpp
    tests/test_ct_import.cpp
    tests/test_lua_text.cpp
    tests/test_trainer_layout.cpp
    tests/test_overlay_model.cpp
    tests/test_mod_packager.cpp
    tests/test_ct_tree.cpp
    tests/test_hook_expr.cpp
    tests/test_timer_scale.cpp
    tests/test_snapshot.cpp
    tests/test_cheat_health.cpp
    tests/test_cluster.cpp
    tests/test_pe_target.cpp
    tests/test_symbols.cpp
    tests/test_call_graph.cpp
    tests/test_re_workflows.cpp
    tests/test_project.cpp
    tests/test_embedded_runtime.cpp
    tool/trainer.cpp
    tool/struct_codegen.cpp
    tool/xref_index.cpp
    tool/signature.cpp
    tool/recipe.cpp
    tool/ct_import.cpp
    tool/lua_text.cpp
    tool/trainer_layout.cpp
    tool/mod_packager.cpp
    tool/string_replace.cpp
    tool/ct_tree.cpp
    tool/hook_expr.cpp
    tool/timer_scale.cpp
    tool/snapshot.cpp
    tool/cheat_health.cpp
    tool/cluster.cpp
    tool/pe_target.cpp
    tool/symbol_store.cpp
    tool/call_graph.cpp
    tool/re_workflows.cpp
    tool/project.cpp
    tool/embedded_runtime.cpp
    src/overlay/umf_overlay_model.c
    tool/backend.cpp
    tool/debug_controller.cpp
    tool/autoasm.cpp
    tool/code_effects.cpp
    src/mem/umf_asm.c
)
target_compile_definitions(hexforge_data_test PRIVATE HX_DATA_TEST_MAIN HX_SOURCE_DIR="${CMAKE_SOURCE_DIR}")
target_include_directories(hexforge_data_test PRIVATE ${CMAKE_SOURCE_DIR}/include)
target_link_libraries(hexforge_data_test PRIVATE Zydis::Zydis user32 advapi32 dbghelp imagehlp winhttp shell32)
add_dependencies(hexforge_data_test hexforge_patch_fixture)

# B4: measured scan baseline plus the AVX2-vs-scalar equivalence proof.
# Scans this process's own memory; never reserves a debugger.
add_executable(hexforge_scan_bench
    tests/bench_scan.cpp
    tool/backend.cpp
    tool/debug_controller.cpp
    src/mem/umf_asm.c
)
target_include_directories(hexforge_scan_bench PRIVATE ${CMAKE_SOURCE_DIR}/include)
target_link_libraries(hexforge_scan_bench PRIVATE Zydis::Zydis advapi32)

# Phase E / manual test 19.18: verify a real 32-bit target is detected and
# refuses script patching. Spawns SysWOW64\attrib.exe (a genuine x86 image;
# SysWOW64\notepad.exe is a stub that redirects to the x64 packaged app).
add_executable(hexforge_32bit_probe
    tests/probe_32bit.cpp
    tool/backend.cpp
    tool/debug_controller.cpp
    tool/autoasm.cpp
    tool/code_effects.cpp
    tool/patch_admission.cpp
    tool/leaf_cave.cpp
    src/mem/umf_asm.c
)
target_include_directories(hexforge_32bit_probe PRIVATE ${CMAKE_SOURCE_DIR}/include)
target_link_libraries(hexforge_32bit_probe PRIVATE Zydis::Zydis advapi32)

# Proves Target::write_code against a live child under thread churn.
add_executable(hexforge_code_write_probe
    tests/probe_code_write.cpp
    tool/backend.cpp
    tool/debug_controller.cpp
    src/mem/umf_asm.c
    tool/autoasm.cpp
    tool/code_effects.cpp
    tool/patch_admission.cpp
    tool/leaf_cave.cpp
)
target_include_directories(hexforge_code_write_probe PRIVATE ${CMAKE_SOURCE_DIR}/include ${CMAKE_SOURCE_DIR}/tests)
target_link_libraries(hexforge_code_write_probe PRIVATE Zydis::Zydis advapi32)
add_dependencies(hexforge_code_write_probe hexforge_patch_fixture)

# Proves the end-of-frame ImGui disabled-stack guard detects an imbalance.
add_executable(hexforge_ui_stack_test
    tests/test_ui_stack.cpp
)
target_link_libraries(hexforge_ui_stack_test PRIVATE imgui::imgui)

# Deterministic ownership failures run independently of real process fixtures.
add_executable(hexforge_controller_test
    tests/test_debug_controller.cpp
    tool/debug_controller.cpp
)
target_compile_definitions(hexforge_controller_test PRIVATE HX_CONTROLLER_TEST_MAIN)

add_executable(hexforge_debugger_native_test
    tests/test_debugger_native.cpp
    tool/backend.cpp
    tool/debug_controller.cpp
    tool/autoasm.cpp
    tool/code_effects.cpp
    tool/patch_admission.cpp
    src/mem/umf_asm.c
)
target_compile_definitions(hexforge_debugger_native_test PRIVATE HX_NATIVE_DEBUGGER_TEST_MAIN)
target_include_directories(hexforge_debugger_native_test PRIVATE ${CMAKE_SOURCE_DIR}/include)
target_link_libraries(hexforge_debugger_native_test PRIVATE Zydis::Zydis)
target_link_libraries(hexforge_debugger_native_test PRIVATE advapi32)
add_dependencies(hexforge_debugger_native_test hexforge_patch_fixture)

add_executable(hexforge_injection_test
    tests/test_injection.cpp
    tests/test_backend.cpp
    tool/backend.cpp
    tool/debug_controller.cpp
    tool/autoasm.cpp
    tool/code_effects.cpp
    tool/trainer.cpp
    tool/struct_codegen.cpp
    tool/xref_index.cpp
    tool/signature.cpp
    tool/recipe.cpp
    tool/ct_import.cpp
    tool/lua_text.cpp
    tool/trainer_layout.cpp
    tool/string_replace.cpp
    src/mem/umf_asm.c
)
target_include_directories(hexforge_injection_test PRIVATE include)
target_compile_definitions(hexforge_injection_test PRIVATE HX_INJECTION_TEST_MAIN)
target_link_libraries(hexforge_injection_test PRIVATE Zydis::Zydis user32 advapi32)

add_executable(hexforge_patch_admission_test
    tests/test_patch_admission.cpp
    tool/patch_admission.cpp
)
target_compile_definitions(hexforge_patch_admission_test PRIVATE HX_PATCH_ADMISSION_TEST_MAIN)
target_include_directories(hexforge_patch_admission_test PRIVATE ${CMAKE_SOURCE_DIR}/include)
target_link_libraries(hexforge_patch_admission_test PRIVATE Zydis::Zydis)
target_sources(hexforge_trainer PRIVATE tool/patch_admission.cpp)
target_sources(hexforge_data_test PRIVATE tool/patch_admission.cpp)
target_sources(hexforge_injection_test PRIVATE tool/patch_admission.cpp)

add_executable(hexforge_runtime_unload_test
    tests/test_runtime_unload.cpp
    tool/backend.cpp
    tool/debug_controller.cpp
    tool/autoasm.cpp
    tool/code_effects.cpp
    tool/patch_admission.cpp
    tool/ipc.cpp
    src/mem/umf_asm.c
)
target_include_directories(hexforge_runtime_unload_test PRIVATE include)
target_link_libraries(hexforge_runtime_unload_test PRIVATE Zydis::Zydis user32 advapi32)
add_dependencies(hexforge_runtime_unload_test umf_runtime hexforge_patch_fixture)

add_executable(hexforge_veh_watch_native_test
    tests/test_veh_watch_native.cpp
    tool/backend.cpp
    tool/debug_controller.cpp
    tool/autoasm.cpp
    tool/code_effects.cpp
    tool/patch_admission.cpp
    tool/ipc.cpp
    src/mem/umf_asm.c
)
target_include_directories(hexforge_veh_watch_native_test PRIVATE include)
target_link_libraries(hexforge_veh_watch_native_test PRIVATE Zydis::Zydis user32 advapi32)
add_dependencies(hexforge_veh_watch_native_test umf_runtime hexforge_patch_fixture)

# ── Headless read-only CLI (ADR-057; --mcp removed in v2.6.0) ──
add_executable(hexforge_cli
    tool/cli_main.cpp
    tool/pe_target.cpp
    tool/aob_migrator.cpp
    tool/snapshot.cpp
    tool/backend.cpp
    tool/debug_controller.cpp
    tool/autoasm.cpp
    tool/code_effects.cpp
    tool/patch_admission.cpp
    tool/ipc.cpp
    src/mem/umf_asm.c
)
target_include_directories(hexforge_cli PRIVATE ${CMAKE_SOURCE_DIR}/include)
target_link_libraries(hexforge_cli PRIVATE Zydis::Zydis imagehlp user32 advapi32)

# ── Install ──
install(TARGETS umf_runtime umf_launcher RUNTIME DESTINATION bin)
install(DIRECTORY include/umf DESTINATION include)
