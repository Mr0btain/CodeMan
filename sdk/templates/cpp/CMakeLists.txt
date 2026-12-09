# A CodeMan extension in C++: a WebAssembly component for the `extension` world in wit/.
# Configure with the WASI SDK's toolchain, and wit-bindgen on PATH (or -DWIT_BINDGEN=...):
#   cmake -B build -DCMAKE_TOOLCHAIN_FILE=<wasi-sdk>/share/cmake/wasi-sdk-p2.cmake
#   cmake --build build
# The component is copied beside codeman-extension.json as extension.wasm, so this folder is the pack.
cmake_minimum_required(VERSION 3.25)
project(codeman_extension C CXX)

set(CMAKE_CXX_STANDARD 23) # the bindings use std::expected
set(CMAKE_CXX_STANDARD_REQUIRED ON)

find_program(WIT_BINDGEN wit-bindgen REQUIRED)

# The bindings, made from wit/ at build time
set(bindings "${CMAKE_CURRENT_BINARY_DIR}/bindings")
add_custom_command(
    OUTPUT "${bindings}/extension.cpp" "${bindings}/extension_cpp.h" "${bindings}/wit.h"
           "${bindings}/extension_component_type.o"
    COMMAND "${WIT_BINDGEN}" cpp "${CMAKE_CURRENT_SOURCE_DIR}/wit" --world extension --out-dir "${bindings}"
    DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/wit/extension.wit"
    COMMENT "Making the bindings from wit/"
)
set_source_files_properties("${bindings}/extension_component_type.o" PROPERTIES EXTERNAL_OBJECT TRUE GENERATED TRUE)

add_executable(extension
    src/extension.cpp
    "${bindings}/extension.cpp"
    "${bindings}/extension_component_type.o" # names the world in the component
)
target_include_directories(extension PRIVATE "${bindings}")
target_compile_options(extension PRIVATE -fno-exceptions -Os)
# A reactor: no main(), CodeMan calls its exports. -s keeps it small
target_link_options(extension PRIVATE -mexec-model=reactor -s)

add_custom_command(TARGET extension POST_BUILD
    COMMAND "${CMAKE_COMMAND}" -E copy "$<TARGET_FILE:extension>" "${CMAKE_CURRENT_SOURCE_DIR}/extension.wasm")
