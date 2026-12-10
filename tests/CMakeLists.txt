# The stand-in language server the LSP tests talk to
add_executable(codeman-fake-lsp-server fake_lsp_server.cpp)
target_link_libraries(codeman-fake-lsp-server PRIVATE nlohmann_json::nlohmann_json)

add_executable(codeman-tests main.cpp text_buffer_tests.cpp syntax_tests.cpp lsp_tests.cpp core_tests.cpp project_tests.cpp keymap_tests.cpp edit_model_tests.cpp search_tests.cpp find_tests.cpp pack_tests.cpp completion_tests.cpp workspace_edit_tests.cpp semantic_tests.cpp hierarchy_tests.cpp indent_tests.cpp install_tests.cpp cmake_tests.cpp build_output_tests.cpp run_config_tests.cpp ctest_tests.cpp toolchain_tests.cpp make_tests.cpp debug_tests.cpp terminal_tests.cpp vcs_tests.cpp symbol_tests.cpp jdk_tests.cpp extension_host_tests.cpp panel_tests.cpp installer_tests.cpp jdk_download_tests.cpp new_project_tests.cpp wasm_grammar_tests.cpp updates_tests.cpp crash_tests.cpp docs_tests.cpp)
target_link_libraries(codeman-tests PRIVATE codeman-core codeman-ext codeman-ui doctest::doctest)
target_compile_definitions(codeman-tests PRIVATE CM_FAKE_LSP_SERVER="$<TARGET_FILE:codeman-fake-lsp-server>"
                                                  CM_TEST_EXTENSIONS="${CMAKE_CURRENT_SOURCE_DIR}/extensions"
                                                  CM_SDK_SAMPLES="${PROJECT_SOURCE_DIR}/sdk/samples"
                                                  CM_SDK="${PROJECT_SOURCE_DIR}/sdk"
                                                  CM_DOCS="${PROJECT_SOURCE_DIR}/docs")
add_dependencies(codeman-tests codeman-fake-lsp-server)
add_test(NAME codeman-tests COMMAND codeman-tests)
