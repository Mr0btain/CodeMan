# codeman: the IDE itself
add_executable(codeman
    main.cpp
    EditorArea.cpp
    ExtensionManager.cpp
    JdkManager.cpp
    UpdateCheck.cpp
    CrashReporter.cpp
    NewProjectDialog.cpp
    ExtensionPanel.cpp
    FindBar.cpp
    FindInFilesView.cpp
    Timers.cpp
    ToolWindows.cpp
    Annotations.cpp
    CodeCompletion.cpp
    CodeInsight.cpp
    Refactoring.cpp
    LanguageServers.cpp
    ProblemsView.cpp
    StructureView.cpp
    HierarchyView.cpp
    CMakeProjects.cpp
    CMakeView.cpp
    Builds.cpp
    Runs.cpp
    Debugs.cpp
    DebugView.cpp
    TerminalView.cpp
    Vcs.cpp
    CommitView.cpp
    GitLogView.cpp
    JavaBuildView.cpp
    DiffView.cpp
    Tests.cpp
    TestsView.cpp
    OutputView.cpp
    ProcessRunner.cpp
    Tooltips.cpp
    ProjectView.cpp
    QuickOpen.cpp
    Workbench.cpp
)
target_link_libraries(codeman PRIVATE codeman-ui codeman-ext RmlUi::Debugger SDL3::SDL3-static)
target_include_directories(codeman PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}")
# The self-test loads the tests' own code extension
target_compile_definitions(codeman PRIVATE CM_TEST_EXTENSIONS="${PROJECT_SOURCE_DIR}/tests/extensions"
                                           CM_SDK_SAMPLES="${PROJECT_SOURCE_DIR}/sdk/samples")

file(GLOB_RECURSE CM_APP_UI CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/ui/*")
tmui_embed_resources(codeman NAME codeman ROOT "${CMAKE_CURRENT_SOURCE_DIR}/ui" FILES ${CM_APP_UI})

if(WIN32)
    set_target_properties(codeman PROPERTIES WIN32_EXECUTABLE TRUE)
endif()
