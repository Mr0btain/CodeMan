# CodeMan's own third party libraries, fetched at pinned versions like the kit's. MIT unless it says otherwise.
include(FetchContent)

# --- tree-sitter: incremental parsing for highlighting, folding and outline ---
FetchContent_Declare(treesitter
    GIT_REPOSITORY https://github.com/tree-sitter/tree-sitter.git
    GIT_TAG v0.27.2   # the first written for wasmtime 48, which WASM grammars run in
    GIT_SHALLOW TRUE
    SOURCE_SUBDIR do-not-build   # only the sources; the library is built below
)
FetchContent_Declare(treesitter_c
    GIT_REPOSITORY https://github.com/tree-sitter/tree-sitter-c.git
    GIT_TAG v0.24.1
    GIT_SHALLOW TRUE
    SOURCE_SUBDIR do-not-build
)
FetchContent_Declare(treesitter_cpp
    GIT_REPOSITORY https://github.com/tree-sitter/tree-sitter-cpp.git
    GIT_TAG v0.23.4
    GIT_SHALLOW TRUE
    SOURCE_SUBDIR do-not-build
)
FetchContent_Declare(treesitter_cmake
    GIT_REPOSITORY https://github.com/uyha/tree-sitter-cmake.git
    GIT_TAG v0.7.6
    GIT_SHALLOW TRUE
    SOURCE_SUBDIR do-not-build
)
FetchContent_Declare(treesitter_java
    GIT_REPOSITORY https://github.com/tree-sitter/tree-sitter-java.git
    GIT_TAG v0.23.5
    GIT_SHALLOW TRUE
    SOURCE_SUBDIR do-not-build
)
FetchContent_Declare(treesitter_kotlin
    GIT_REPOSITORY https://github.com/fwcd/tree-sitter-kotlin.git
    GIT_TAG 0.3.8
    GIT_SHALLOW TRUE
    SOURCE_SUBDIR do-not-build
)
FetchContent_MakeAvailable(treesitter treesitter_c treesitter_cpp treesitter_cmake treesitter_java treesitter_kotlin)

add_library(cm_treesitter STATIC "${treesitter_SOURCE_DIR}/lib/src/lib.c")
target_include_directories(cm_treesitter SYSTEM
    PUBLIC "${treesitter_SOURCE_DIR}/lib/include"
    PRIVATE "${treesitter_SOURCE_DIR}/lib/src" "${treesitter_SOURCE_DIR}/lib/src/wasm")
set_target_properties(cm_treesitter PROPERTIES C_STANDARD 11 POSITION_INDEPENDENT_CODE ON)
if(NOT MSVC)
    target_compile_definitions(cm_treesitter PRIVATE _POSIX_C_SOURCE=200112L _DEFAULT_SOURCE)
endif()

# The C++ grammar. Its parser.c is large; build it optimized even in Debug so parsing stays fast
add_library(cm_grammar_cpp STATIC
    "${treesitter_cpp_SOURCE_DIR}/src/parser.c"
    "${treesitter_cpp_SOURCE_DIR}/src/scanner.c")
target_include_directories(cm_grammar_cpp PRIVATE "${treesitter_cpp_SOURCE_DIR}/src")
target_link_libraries(cm_grammar_cpp PRIVATE cm_treesitter)
set_target_properties(cm_grammar_cpp PROPERTIES C_STANDARD 11)
if(MSVC)
    target_compile_options(cm_grammar_cpp PRIVATE /O2 /w)
else()
    target_compile_options(cm_grammar_cpp PRIVATE -O2 -w)
endif()

# The CMake grammar, for the cmake pack
add_library(cm_grammar_cmake STATIC
    "${treesitter_cmake_SOURCE_DIR}/src/parser.c"
    "${treesitter_cmake_SOURCE_DIR}/src/scanner.c")
target_include_directories(cm_grammar_cmake PRIVATE "${treesitter_cmake_SOURCE_DIR}/src")
target_link_libraries(cm_grammar_cmake PRIVATE cm_treesitter)
set_target_properties(cm_grammar_cmake PROPERTIES C_STANDARD 11)
if(MSVC)
    target_compile_options(cm_grammar_cmake PRIVATE /O2 /w)
else()
    target_compile_options(cm_grammar_cmake PRIVATE -O2 -w)
endif()

# The Java grammar, for the java pack (no external scanner)
add_library(cm_grammar_java STATIC "${treesitter_java_SOURCE_DIR}/src/parser.c")
target_include_directories(cm_grammar_java PRIVATE "${treesitter_java_SOURCE_DIR}/src")
target_link_libraries(cm_grammar_java PRIVATE cm_treesitter)
set_target_properties(cm_grammar_java PROPERTIES C_STANDARD 11)
if(MSVC)
    target_compile_options(cm_grammar_java PRIVATE /O2 /w)
else()
    target_compile_options(cm_grammar_java PRIVATE -O2 -w)
endif()

# The Kotlin grammar, for the kotlin pack (fwcd's: tree-sitter-grammars' 1.1.0 can't parse an annotation on the line
# before a class), with its external scanner
add_library(cm_grammar_kotlin STATIC
    "${treesitter_kotlin_SOURCE_DIR}/src/parser.c"
    "${treesitter_kotlin_SOURCE_DIR}/src/scanner.c")
target_include_directories(cm_grammar_kotlin PRIVATE "${treesitter_kotlin_SOURCE_DIR}/src")
target_link_libraries(cm_grammar_kotlin PRIVATE cm_treesitter)
set_target_properties(cm_grammar_kotlin PROPERTIES C_STANDARD 11)
if(MSVC)
    target_compile_options(cm_grammar_kotlin PRIVATE /O2 /w)
else()
    target_compile_options(cm_grammar_kotlin PRIVATE -O2 -w)
endif()

# --- miniz: reading the zip archives language servers are downloaded in ---
FetchContent_Declare(miniz
    URL https://github.com/richgel999/miniz/releases/download/3.1.2/miniz-3.1.2.zip
    URL_HASH SHA256=f0446d863f9c19926ad9483c523fdc42e42b8d4a6a431d27e09d49c79a140d9a
    DOWNLOAD_EXTRACT_TIMESTAMP TRUE
    SOURCE_SUBDIR do-not-build   # one .c file, built below
)
FetchContent_MakeAvailable(miniz)
add_library(cm_miniz STATIC "${miniz_SOURCE_DIR}/miniz.c")
target_include_directories(cm_miniz PUBLIC "${miniz_SOURCE_DIR}")
# Its own names only: FreeType may bring zlib's
target_compile_definitions(cm_miniz PUBLIC MINIZ_NO_ZLIB_COMPATIBLE_NAMES)
set_target_properties(cm_miniz PROPERTIES C_STANDARD 11 POSITION_INDEPENDENT_CODE ON)
if(MSVC)
    target_compile_options(cm_miniz PRIVATE /O2 /w)
else()
    target_compile_options(cm_miniz PRIVATE -O2 -w)
endif()

# --- nlohmann/json: JSON-RPC for LSP and DAP ---
FetchContent_Declare(json
    URL https://github.com/nlohmann/json/releases/download/v3.12.0/json.tar.xz
    URL_HASH SHA256=42f6e95cad6ec532fd372391373363b62a14af6d771056dbfc86160e6dfff7aa
    DOWNLOAD_EXTRACT_TIMESTAMP TRUE
)
set(JSON_Install OFF CACHE BOOL "" FORCE)
FetchContent_MakeAvailable(json)

# --- PCRE2 (BSD): regular expressions for find and replace, in a file and across the project ---
# Only the 8-bit library, static, with the JIT. efsw below forces the cache's BUILD_STATIC_LIBS off, so shadow it here
set(BUILD_STATIC_LIBS ON)
set(PCRE2_BUILD_PCRE2_8 ON CACHE BOOL "" FORCE)
set(PCRE2_BUILD_PCRE2_16 OFF CACHE BOOL "" FORCE)
set(PCRE2_BUILD_PCRE2_32 OFF CACHE BOOL "" FORCE)
set(PCRE2_SUPPORT_JIT ON CACHE BOOL "" FORCE)
set(PCRE2_SUPPORT_UNICODE ON CACHE BOOL "" FORCE)
set(PCRE2_BUILD_PCRE2GREP OFF CACHE BOOL "" FORCE)
set(PCRE2_BUILD_TESTS OFF CACHE BOOL "" FORCE)
set(PCRE2_STATIC_PIC ON CACHE BOOL "" FORCE)
FetchContent_Declare(pcre2
    GIT_REPOSITORY https://github.com/PCRE2Project/pcre2.git
    GIT_TAG pcre2-10.45
    GIT_SHALLOW TRUE
    SYSTEM
)
FetchContent_MakeAvailable(pcre2)
unset(BUILD_STATIC_LIBS)

# --- efsw: watching the project for changes made outside CodeMan ---
# BUILD_SHARED_LIBS is off (the kit sets it), so the efsw target itself is static; skip its extra copy and tools
set(BUILD_STATIC_LIBS OFF CACHE BOOL "" FORCE)
set(BUILD_TEST_APP OFF CACHE BOOL "" FORCE)
set(BUILD_AGENT OFF CACHE BOOL "" FORCE)
set(EFSW_INSTALL OFF CACHE BOOL "" FORCE)
FetchContent_Declare(efsw
    GIT_REPOSITORY https://github.com/SpartanJ/efsw.git
    GIT_TAG 1.7.4
    GIT_SHALLOW TRUE
    SYSTEM
)
FetchContent_MakeAvailable(efsw)

# --- libvterm: terminal emulation for the Terminal window (MIT; Neovim's too). The release tarball has its
# generated encoding tables, so no Perl is needed ---
FetchContent_Declare(libvterm
    URL https://www.leonerd.org.uk/code/libvterm/libvterm-0.3.3.tar.gz
    URL_HASH SHA256=09156f43dd2128bd347cbeebe50d9a571d32c64e0cf18d211197946aff7226e0
    DOWNLOAD_EXTRACT_TIMESTAMP TRUE
    SOURCE_SUBDIR do-not-build   # its own build is a Makefile with libtool; built below
)
FetchContent_MakeAvailable(libvterm)
add_library(cm_vterm STATIC
    "${libvterm_SOURCE_DIR}/src/encoding.c"
    "${libvterm_SOURCE_DIR}/src/keyboard.c"
    "${libvterm_SOURCE_DIR}/src/mouse.c"
    "${libvterm_SOURCE_DIR}/src/parser.c"
    "${libvterm_SOURCE_DIR}/src/pen.c"
    "${libvterm_SOURCE_DIR}/src/screen.c"
    "${libvterm_SOURCE_DIR}/src/state.c"
    "${libvterm_SOURCE_DIR}/src/unicode.c"
    "${libvterm_SOURCE_DIR}/src/vterm.c")
target_include_directories(cm_vterm SYSTEM PUBLIC "${libvterm_SOURCE_DIR}/include")
target_include_directories(cm_vterm PRIVATE "${libvterm_SOURCE_DIR}/src")
set_target_properties(cm_vterm PROPERTIES C_STANDARD 99 POSITION_INDEPENDENT_CODE ON)
if(MSVC)
    target_compile_options(cm_vterm PRIVATE /O2 /w)
else()
    target_compile_definitions(cm_vterm PRIVATE _XOPEN_SOURCE=600 _DEFAULT_SOURCE)
    target_compile_options(cm_vterm PRIVATE -O2 -w)
endif()

# --- doctest: unit tests (the kit only fetches it when it builds its own tests) ---
if(CODEMAN_BUILD_TESTS AND NOT TARGET doctest::doctest)
    FetchContent_Declare(doctest
        GIT_REPOSITORY https://github.com/doctest/doctest.git
        GIT_TAG v2.5.3
        GIT_SHALLOW TRUE
        SYSTEM
    )
    set(DOCTEST_NO_INSTALL ON CACHE BOOL "" FORCE)
    FetchContent_MakeAvailable(doctest)
endif()

include(${CMAKE_CURRENT_LIST_DIR}/Wasmtime.cmake)

# Grammars built to WebAssembly (a pack's "grammar": {"wasm": ...}) run in the same wasmtime
if(TARGET cm_wasmtime)
    target_compile_definitions(cm_treesitter PRIVATE TREE_SITTER_FEATURE_WASM)
    target_link_libraries(cm_treesitter PUBLIC cm_wasmtime)
endif()
