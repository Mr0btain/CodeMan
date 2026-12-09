cmake_minimum_required(VERSION 3.25)

project(CodeMan VERSION 0.1.0 LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(APPLE AND NOT CMAKE_OSX_DEPLOYMENT_TARGET)
    set(CMAKE_OSX_DEPLOYMENT_TARGET "11.0" CACHE STRING "" FORCE)
endif()

option(CODEMAN_BUILD_SPIKE "Build the Phase 0 spike" ${PROJECT_IS_TOP_LEVEL})
option(CODEMAN_BUILD_TESTS "Build the tests" ${PROJECT_IS_TOP_LEVEL})

# Tm-UI-Kit-Cpp: a checkout next to this repo (../Tm-UI-Kit-Cpp) or TMUI_SOURCE_DIR if there is one, else this release
include(cmake/TmUiKit.cmake)
tmui_add_kit(TAG v0.1.0)
include(cmake/Dependencies.cmake)
include(cmake/EmbedText.cmake)

# The version, for the app to show (codeman/Version.hpp)
set(CODEMAN_BUILD_ID "" CACHE STRING "What this build is beyond its version (CI gives a commit); empty for a release")
set(CODEMAN_HOMEPAGE "https://github.com/Mr0btain/CodeMan" CACHE STRING "Where CodeMan's home page and releases are")
set(CODEMAN_ISSUES_URL "${CODEMAN_HOMEPAGE}/issues/new" CACHE STRING
    "Where a crash report becomes an issue (a GitHub repository's issues/new); empty for nowhere")
set(CODEMAN_UPDATE_URL "https://api.github.com/repos/Mr0btain/CodeMan/releases/latest" CACHE STRING
    "Where the update check asks for the newest release: GitHub's latest-release API, or the same JSON; empty for none")
configure_file(cmake/Version.hpp.in "${CMAKE_BINARY_DIR}/generated/codeman/Version.hpp" @ONLY)

add_subdirectory(src)
include(cmake/Packaging.cmake)

if(CODEMAN_BUILD_SPIKE)
    add_subdirectory(spike)
endif()

if(CODEMAN_BUILD_TESTS)
    enable_testing()
    add_subdirectory(tests)
    # Screens and UI code are styled only through the kit: no hard coded colors, sizes, radii or fonts
    tmui_check_rules(codeman-ui-uses-the-kit PATHS spike/ui src/ui src/app spike/main.cpp)
endif()
