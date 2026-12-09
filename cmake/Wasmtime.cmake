# wasmtime (Apache-2.0 WITH LLVM-exception): the runtime code extensions run in (Phase 8). Its C API comes as a
# prebuilt release for each platform, so the build needs no Rust. Linked statically: about 20 MB in a release build.
# Off (CODEMAN_WASM=OFF), CodeMan builds without it and code extensions say they can't run.
option(CODEMAN_WASM "Build the WebAssembly extension host (wasmtime)" ON)
if(NOT CODEMAN_WASM)
    return()
endif()

set(CM_WASMTIME_VERSION 48.0.11)
set(CM_WASMTIME_URL "https://github.com/bytecodealliance/wasmtime/releases/download/v${CM_WASMTIME_VERSION}")
# One archive per platform, with its SHA-256 from the release
set(CM_WASMTIME_aarch64-linux tar.xz 38131da38244a637381e984a5423272f0049a89c0153cfd5e13ceee057d017b4)
set(CM_WASMTIME_x86_64-linux tar.xz e19c436df3926a5e7010fd2540e21e6d6d6e4542278bb4e8a332c8020844b8b6)
set(CM_WASMTIME_aarch64-macos tar.xz b9136e7a23ba1755546630808ebee3a23492f27acfdf9eb0630a582738bcede4)
set(CM_WASMTIME_x86_64-macos tar.xz a8b4282ed019176508a08354e185035ad7c5730919f254c9aa5fecc2f0577cb4)
set(CM_WASMTIME_aarch64-windows zip 69a49641f11a9df159439e337b55ad152160ba7d75212a7bdb99cb16268d4091)
set(CM_WASMTIME_x86_64-windows zip ac85fed2dc7cfed8daab447afc436968e1ac18028a03ae39fd4d33ebd4c4c06d)

# Fetches the archive for [platform] ("aarch64-linux"); its folder goes in [out]
function(cm_fetch_wasmtime platform out)
    list(GET CM_WASMTIME_${platform} 0 extension)
    list(GET CM_WASMTIME_${platform} 1 hash)
    string(REPLACE "-" "_" name "wasmtime_${platform}")
    FetchContent_Declare(${name}
        URL "${CM_WASMTIME_URL}/wasmtime-v${CM_WASMTIME_VERSION}-${platform}-c-api.${extension}"
        URL_HASH SHA256=${hash}
        DOWNLOAD_EXTRACT_TIMESTAMP TRUE
        SOURCE_SUBDIR do-not-build)
    FetchContent_MakeAvailable(${name})
    set(${out} "${${name}_SOURCE_DIR}" PARENT_SCOPE)
endfunction()

if(WIN32)
    set(cm_wasm_os windows)
elseif(APPLE)
    set(cm_wasm_os macos)
else()
    set(cm_wasm_os linux)
endif()
if(CMAKE_SYSTEM_PROCESSOR MATCHES "^(aarch64|arm64|ARM64)$" OR CMAKE_GENERATOR_PLATFORM STREQUAL "ARM64")
    set(cm_wasm_arch aarch64)
else()
    set(cm_wasm_arch x86_64)
endif()

if(APPLE AND CMAKE_OSX_ARCHITECTURES MATCHES ";")
    # A universal build: both archives, their libraries joined with lipo
    cm_fetch_wasmtime(aarch64-macos arm_dir)
    cm_fetch_wasmtime(x86_64-macos x86_dir)
    set(cm_wasmtime_include "${arm_dir}/include")
    set(CM_WASMTIME_LICENSE "${arm_dir}/LICENSE")
    set(cm_wasmtime_lib "${CMAKE_BINARY_DIR}/wasmtime-universal/libwasmtime.a")
    if(NOT EXISTS "${cm_wasmtime_lib}")
        file(MAKE_DIRECTORY "${CMAKE_BINARY_DIR}/wasmtime-universal")
        execute_process(COMMAND lipo -create "${arm_dir}/lib/libwasmtime.a" "${x86_dir}/lib/libwasmtime.a"
                                -output "${cm_wasmtime_lib}" COMMAND_ERROR_IS_FATAL ANY)
    endif()
else()
    if(NOT DEFINED CM_WASMTIME_${cm_wasm_arch}-${cm_wasm_os})
        message(FATAL_ERROR "No wasmtime build for ${cm_wasm_arch}-${cm_wasm_os}: configure with -DCODEMAN_WASM=OFF")
    endif()
    cm_fetch_wasmtime(${cm_wasm_arch}-${cm_wasm_os} dir)
    set(cm_wasmtime_include "${dir}/include")
    set(CM_WASMTIME_LICENSE "${dir}/LICENSE")
    if(WIN32)
        set(cm_wasmtime_lib "${dir}/lib/wasmtime.lib")
    else()
        set(cm_wasmtime_lib "${dir}/lib/libwasmtime.a")
    endif()
endif()

add_library(cm_wasmtime STATIC IMPORTED GLOBAL)
set_target_properties(cm_wasmtime PROPERTIES IMPORTED_LOCATION "${cm_wasmtime_lib}")
target_include_directories(cm_wasmtime SYSTEM INTERFACE "${cm_wasmtime_include}")
if(WIN32)
    # Static: no dllimport
    target_compile_definitions(cm_wasmtime INTERFACE WASM_API_EXTERN= WASI_API_EXTERN=)
    target_link_libraries(cm_wasmtime INTERFACE ws2_32 advapi32 userenv ntdll shell32 ole32 bcrypt)
elseif(APPLE)
    target_link_libraries(cm_wasmtime INTERFACE "-framework CoreFoundation")
else()
    target_link_libraries(cm_wasmtime INTERFACE pthread dl m)
endif()
