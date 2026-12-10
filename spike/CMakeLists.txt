# The original spike (docs/DEVELOPING.md): the editor element, tree-sitter highlighting and clangd diagnostics in one window
add_executable(codeman-spike main.cpp)
target_link_libraries(codeman-spike PRIVATE codeman-ui RmlUi::Debugger SDL3::SDL3-static)
target_compile_definitions(codeman-spike PRIVATE CM_SPIKE_SAMPLE_DIR="${CMAKE_CURRENT_SOURCE_DIR}/sample")

file(GLOB_RECURSE CM_SPIKE_UI CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/ui/*")
tmui_embed_resources(codeman-spike NAME spike ROOT "${CMAKE_CURRENT_SOURCE_DIR}/ui" FILES ${CM_SPIKE_UI})

if(WIN32)
    set_target_properties(codeman-spike PROPERTIES WIN32_EXECUTABLE FALSE)
endif()
