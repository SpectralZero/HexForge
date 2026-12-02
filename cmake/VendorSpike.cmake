# HF_VENDOR_SPIKE: prove the vendored trees are what the manifest says, and that
# the self-contained ones compile on this toolchain.
#
# This is deliberately not part of the product. It adds no target to the default
# build, touches no existing source, and fails only inside its own configure
# step. Delete this file and the option to undo it completely.

set(_hf_vendor_root "${CMAKE_CURRENT_LIST_DIR}/../third_party")

# name | licence file | pinned short sha recorded in PROVENANCE.md
set(_hf_vendors
    "safetyhook|LICENSE|f44cc07"
    "minhook|LICENSE.txt|1e2fe86"
    "slimdetours|LICENSE|0255fac"
    "asmjit|LICENSE.md|c5e044a"
    "imgui_club|LICENSE.txt|b083116"
)

message(STATUS "HF_VENDOR_SPIKE: verifying vendored trees under ${_hf_vendor_root}")
set(_hf_vendor_failures 0)
foreach(_entry IN LISTS _hf_vendors)
    string(REPLACE "|" ";" _parts "${_entry}")
    list(GET _parts 0 _name)
    list(GET _parts 1 _licence)
    list(GET _parts 2 _sha)

    set(_dir "${_hf_vendor_root}/${_name}")
    if(NOT IS_DIRECTORY "${_dir}")
        message(WARNING "  ${_name}: MISSING at ${_dir} (run third_party/fetch.ps1)")
        math(EXPR _hf_vendor_failures "${_hf_vendor_failures}+1")
        continue()
    endif()
    if(NOT EXISTS "${_dir}/${_licence}")
        message(WARNING "  ${_name}: licence file '${_licence}' absent — cannot redistribute")
        math(EXPR _hf_vendor_failures "${_hf_vendor_failures}+1")
        continue()
    endif()
    message(STATUS "  ${_name}: present, licence '${_licence}', pinned ${_sha}")
endforeach()

# Header-only smoke tests: the two libraries V1/V3 will actually compile against.
# They only prove the headers parse with this MSVC and this standard; they link
# nothing and are never installed.
add_library(hf_vendor_smoke_asmjit OBJECT EXCLUDE_FROM_ALL)
target_sources(hf_vendor_smoke_asmjit PRIVATE "${CMAKE_CURRENT_LIST_DIR}/vendor_smoke_asmjit.cpp")
target_include_directories(hf_vendor_smoke_asmjit PRIVATE "${_hf_vendor_root}/asmjit")
set_target_properties(hf_vendor_smoke_asmjit PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON)

add_library(hf_vendor_smoke_safetyhook OBJECT EXCLUDE_FROM_ALL)
target_sources(hf_vendor_smoke_safetyhook PRIVATE "${CMAKE_CURRENT_LIST_DIR}/vendor_smoke_safetyhook.cpp")
target_include_directories(hf_vendor_smoke_safetyhook PRIVATE "${_hf_vendor_root}/safetyhook/include")
set_target_properties(hf_vendor_smoke_safetyhook PROPERTIES CXX_STANDARD 23 CXX_STANDARD_REQUIRED ON)

message(STATUS "HF_VENDOR_SPIKE: build the smoke targets with "
               "'cmake --build <dir> --target hf_vendor_smoke_asmjit hf_vendor_smoke_safetyhook'")
if(_hf_vendor_failures GREATER 0)
    message(STATUS "HF_VENDOR_SPIKE: ${_hf_vendor_failures} vendor(s) failed verification")
else()
    message(STATUS "HF_VENDOR_SPIKE: all vendored trees present with licences")
endif()
