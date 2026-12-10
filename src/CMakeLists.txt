# codeman-core: no UI. Text buffers, processes, syntax, language server client
add_library(codeman-core STATIC
    core/Commands.cpp
    core/FileWatcher.cpp
    core/Process.cpp
    core/Processes.cpp
    core/Search.cpp
    core/Sha256.cpp
    core/Zip.cpp
    core/Settings.cpp
    core/Socket.cpp
    core/TextBuffer.cpp
    core/CrashReports.cpp
    core/TextFile.cpp
    core/Updates.cpp
    editor/EditModel.cpp
    ext/Installer.cpp
    ext/Packs.cpp
    ext/ServerInstall.cpp
    lsp/Completion.cpp
    lsp/LspClient.cpp
    dap/DapClient.cpp
    dap/Debugger.cpp
    lsp/Semantic.cpp
    lsp/Hierarchy.cpp
    lsp/WorkspaceEdit.cpp
    project/BuildOutput.cpp
    project/CMake.cpp
    project/CTest.cpp
    project/RunConfigs.cpp
    project/Toolchains.cpp
    project/Make.cpp
    project/FileTree.cpp
    project/FindInFiles.cpp
    project/GitIgnore.cpp
    project/Jdks.cpp
    project/JdkDownload.cpp
    project/NewProject.cpp
    project/JavaProject.cpp
    project/JUnit.cpp
    project/Session.cpp
    syntax/Syntax.cpp
    syntax/SymbolIndex.cpp
    syntax/WasmGrammars.cpp
    terminal/Links.cpp
    terminal/Pty.cpp
    terminal/TerminalScreen.cpp
    terminal/TerminalSession.cpp
    vcs/Git.cpp
    vcs/LineDiff.cpp
)
target_include_directories(codeman-core PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}" "${CMAKE_BINARY_DIR}/generated")
target_link_libraries(codeman-core PUBLIC cm_treesitter nlohmann_json::nlohmann_json
                                   PRIVATE cm_grammar_cpp cm_grammar_cmake cm_grammar_java cm_grammar_kotlin cm_miniz cm_vterm efsw pcre2-8-static ${CMAKE_DL_LIBS})
if(TARGET cm_wasmtime)
    # Grammars built to WebAssembly run in tree-sitter's Wasm store (cm_treesitter links wasmtime for it)
    target_compile_definitions(codeman-core PRIVATE CM_WASM_GRAMMARS)
endif()
if(UNIX AND NOT APPLE)
    target_link_libraries(codeman-core PRIVATE util) # forkpty
endif()
if(WIN32)
    target_link_libraries(codeman-core PRIVATE ws2_32) # debug adapters on a port
endif()
# The first-party packs (extensions/), built in
cm_embed_tree(codeman-core NAME packs ROOT "${PROJECT_SOURCE_DIR}/extensions")

# codeman-ext: the host code extensions run in (wasmtime), or a stand-in that says they can't
if(CODEMAN_WASM)
    add_library(codeman-ext STATIC ext/WasmHost.cpp ext/PanelMarkup.cpp)
    target_link_libraries(codeman-ext PUBLIC codeman-core PRIVATE cm_wasmtime)
else()
    add_library(codeman-ext STATIC ext/WasmHostNone.cpp ext/PanelMarkup.cpp)
    target_link_libraries(codeman-ext PUBLIC codeman-core)
endif()

# codeman-ui: the kit-based front end
add_library(codeman-ui STATIC
    ui/EditorElement.cpp
    ui/FontFiles.cpp
    ui/Keymap.cpp
    ui/Markdown.cpp
    ui/TerminalElement.cpp
    ui/TextLayout.cpp
)
target_link_libraries(codeman-ui PUBLIC codeman-core TmUiKit::tmui)

add_subdirectory(app)

foreach(target codeman-core codeman-ext codeman-ui codeman)
    if(MSVC)
        target_compile_options(${target} PRIVATE /W4 /utf-8)
    else()
        # Designated initializers leave the rest at their defaults on purpose
        target_compile_options(${target} PRIVATE -Wall -Wextra -Wno-missing-field-initializers)
    endif()
endforeach()
