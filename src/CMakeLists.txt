# codeman-core: no UI. Text buffers, processes, syntax, language server client
add_library(codeman-core STATIC
    core/Commands.cpp
    core/FileWatcher.cpp
    core/Process.cpp
    core/Search.cpp
    core/Settings.cpp
    core/TextBuffer.cpp
    core/TextFile.cpp
    editor/EditModel.cpp
    lsp/LspClient.cpp
    project/FileTree.cpp
    project/FindInFiles.cpp
    project/GitIgnore.cpp
    project/Session.cpp
    syntax/Syntax.cpp
)
target_include_directories(codeman-core PUBLIC "${CMAKE_CURRENT_SOURCE_DIR}")
target_link_libraries(codeman-core PUBLIC cm_treesitter nlohmann_json::nlohmann_json PRIVATE cm_grammar_cpp efsw pcre2-8-static)
cm_embed_text(codeman-core NAME cpp_highlights FILES ${CM_CPP_HIGHLIGHTS})

# codeman-ui: the kit-based front end
add_library(codeman-ui STATIC
    ui/EditorElement.cpp
    ui/Keymap.cpp
    ui/TextLayout.cpp
)
target_link_libraries(codeman-ui PUBLIC codeman-core TmUiKit::tmui)

add_subdirectory(app)

foreach(target codeman-core codeman-ui codeman)
    if(MSVC)
        target_compile_options(${target} PRIVATE /W4 /utf-8)
    else()
        # Designated initializers leave the rest at their defaults on purpose
        target_compile_options(${target} PRIVATE -Wall -Wextra -Wno-missing-field-initializers)
    endif()
endforeach()
