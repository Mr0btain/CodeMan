cmake_minimum_required(VERSION 3.25)

project(CodeMan VERSION 0.0.1 LANGUAGES C CXX)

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

add_subdirectory(src)

if(CODEMAN_BUILD_SPIKE)
    add_subdirectory(spike)
endif()

if(CODEMAN_BUILD_TESTS)
    enable_testing()
    add_subdirectory(tests)
    # Screens and UI code are styled only through the kit: no hard coded colors, sizes, radii or fonts
    tmui_check_rules(codeman-ui-uses-the-kit PATHS spike/ui src/ui src/app spike/main.cpp)
endif()
