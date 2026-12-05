# Adds Tm-UI-Kit-Cpp to an app: copy this file into the app (say as cmake/TmUiKit.cmake), then
#
#     include(cmake/TmUiKit.cmake)
#     tmui_add_kit(TAG v0.1.0)
#     target_link_libraries(my-app PRIVATE TmUiKit::tmui)       # and TmUiKit::gallery for the app's gallery
#
# The kit is built from source, from the first of (the same order the Kotlin apps use for Tm-UI-Kit):
#   1. TMUI_SOURCE_DIR, a checkout given on the command line or in the environment
#   2. <TM_SHARED_LIBS_DIR>/Tm-UI-Kit-Cpp, with TM_SHARED_LIBS_DIR where you keep the checkouts (cache or environment)
#   3. ../Tm-UI-Kit-Cpp, checked out next to the app
#   4. its public GitHub mirror at TAG, downloaded on the first configure (TM_SHARED_LIBS_REMOTE=<url> gets it from
#      somewhere else, like Gitea)
# In 1 to 3 a change to the kit shows up in the app straight away. Moving to a new release is changing TAG.
#
# After it, tmui_embed_resources (the app's screens and icons, built in) and tmui_check_rules (screens only styled
# through the kit) are there for the app's own targets.

include_guard(GLOBAL)
include(FetchContent)

function(tmui_add_kit)
    cmake_parse_arguments(ARG "" "TAG" "" ${ARGN})
    if(NOT ARG_TAG)
        message(FATAL_ERROR "tmui_add_kit: give the release to use when there's no local checkout, like TAG v0.1.0")
    endif()
    if(TARGET TmUiKit::tmui)
        return()
    endif()

    set(source "")
    set(candidates "")
    foreach(name TMUI_SOURCE_DIR TM_SHARED_LIBS_DIR)
        if(NOT ${name} AND DEFINED ENV{${name}})
            set(${name} "$ENV{${name}}")
        endif()
    endforeach()
    if(TMUI_SOURCE_DIR)
        set(candidates "${TMUI_SOURCE_DIR}")
    endif()
    if(TM_SHARED_LIBS_DIR)
        list(APPEND candidates "${TM_SHARED_LIBS_DIR}/Tm-UI-Kit-Cpp")
    endif()
    list(APPEND candidates "${CMAKE_SOURCE_DIR}/../Tm-UI-Kit-Cpp")
    foreach(candidate IN LISTS candidates)
        cmake_path(ABSOLUTE_PATH candidate NORMALIZE)
        if(EXISTS "${candidate}/cmake/TmUiKit.cmake" AND EXISTS "${candidate}/CMakeLists.txt")
            set(source "${candidate}")
            break()
        endif()
    endforeach()

    set(remote "https://github.com/Mr0btain")
    if(TM_SHARED_LIBS_REMOTE)
        set(remote "${TM_SHARED_LIBS_REMOTE}")
    elseif(DEFINED ENV{TM_SHARED_LIBS_REMOTE})
        set(remote "$ENV{TM_SHARED_LIBS_REMOTE}")
    endif()
    if(source)
        message(STATUS "Tm-UI-Kit-Cpp from ${source}")
        # FetchContent with a source folder given uses it as it is, without downloading
        set(FETCHCONTENT_SOURCE_DIR_TMUIKIT "${source}")
    else()
        message(STATUS "Tm-UI-Kit-Cpp ${ARG_TAG} from ${remote}/Tm-UI-Kit-Cpp.git")
    endif()

    FetchContent_Declare(TmUiKit
        GIT_REPOSITORY "${remote}/Tm-UI-Kit-Cpp.git"
        GIT_TAG "${ARG_TAG}"
        GIT_SHALLOW TRUE
    )
    FetchContent_MakeAvailable(TmUiKit)
endfunction()
