# Packaging (Phase 9, part 1): the app's icon, what's installed where on each platform, the license texts, the full
# packages' tools, and CPack's packages.
#
#   Linux:   <prefix>/bin/codeman, the desktop entry, icons and AppStream metadata under share/, the licenses in
#            share/doc/codeman, the full package's tools in lib/codeman/tools. Packaged as a .tar.gz;
#            packaging/linux/make-appimage.sh turns the same tree into an AppImage.
#   macOS:   CodeMan.app (made at install, so the build folder keeps a plain executable), the licenses and the full
#            package's tools in Contents/Resources. Packaged as a .dmg.
#   Windows: codeman.exe with the licenses and the full package's tools beside it. Packaged as an MSI (WiX 4 or
#            newer) and a .zip.
#
#   cmake --build <build> --target package     (or cpack in the build folder)
#   cmake --install <build> --component codeman --prefix <folder>
#
# Everything here is in the "codeman" component: the dependencies have install rules of their own (headers, static
# libraries) that a package mustn't carry.
#
# -DCODEMAN_BUNDLE_TOOLS=ON makes the full package: install runs cmake/BundleTools.cmake into the tools folder.
include(GNUInstallDirs)

option(CODEMAN_BUNDLE_TOOLS "Install the tools the full package carries: servers, debug adapters, Gradle, Maven, a JDK" OFF)
set(CODEMAN_TOOLS_PLATFORM "" CACHE STRING "The platform whose tools the full package carries (linux-x86_64, macos-arm64, ...); empty for this machine's")
set(CODEMAN_TOOLS_DOWNLOADS "${CMAKE_BINARY_DIR}/tool-downloads" CACHE PATH "Where the full package's tool archives are kept between builds")
set(CODEMAN_TOOLS_ONLY "" CACHE STRING "Only these tools in the full package (a ;-list of ids, for trying it out); empty for all")
set(CODEMAN_TOOLS_JDK "21" CACHE STRING "The Temurin version the full package carries; OFF for none")
option(CODEMAN_STATIC_RUNTIME "Link libstdc++ and libgcc statically, so a Linux package runs where the compiler's are older" OFF)

set(CM_APP_ID com.mr0btain.CodeMan)

# --- The icon: drawn from packaging/codeman.svg at every size, as PNGs, an .ico and an .icns ---
add_executable(cm-make-icons "${PROJECT_SOURCE_DIR}/packaging/make-icons.cpp")
target_link_libraries(cm-make-icons PRIVATE lunasvg::lunasvg cm_miniz)
target_compile_features(cm-make-icons PRIVATE cxx_std_20)
set(CM_ICONS_DIR "${CMAKE_BINARY_DIR}/icons")
set(CM_ICON_SIZES 16 24 32 48 64 128 256 512)
set(cm_icon_files "${CM_ICONS_DIR}/codeman.ico" "${CM_ICONS_DIR}/codeman.icns" "${CM_ICONS_DIR}/1024.png")
foreach(size IN LISTS CM_ICON_SIZES)
    list(APPEND cm_icon_files "${CM_ICONS_DIR}/${size}.png")
endforeach()
add_custom_command(OUTPUT ${cm_icon_files}
    COMMAND cm-make-icons "${PROJECT_SOURCE_DIR}/packaging/codeman.svg" "${CM_ICONS_DIR}"
    DEPENDS cm-make-icons "${PROJECT_SOURCE_DIR}/packaging/codeman.svg"
    COMMENT "Drawing the app's icons")
add_custom_target(codeman-icons ALL DEPENDS ${cm_icon_files})

# The window's own icon is drawn from the same SVG at run time
cm_embed_text(codeman NAME app_icon FILES "${PROJECT_SOURCE_DIR}/packaging/codeman.svg")
target_link_libraries(codeman PRIVATE lunasvg::lunasvg)

if(WIN32)
    # The executable's icon and version information
    configure_file("${PROJECT_SOURCE_DIR}/packaging/windows/codeman.rc.in" "${CMAKE_BINARY_DIR}/codeman.rc" @ONLY)
    target_sources(codeman PRIVATE "${CMAKE_BINARY_DIR}/codeman.rc")
    set_source_files_properties("${CMAKE_BINARY_DIR}/codeman.rc" PROPERTIES OBJECT_DEPENDS "${CM_ICONS_DIR}/codeman.ico")
    add_dependencies(codeman codeman-icons)
endif()

# A crash report's stack is module offsets (core/CrashReports): a release build keeps a PDB beside codeman.exe, which
# the package doesn't carry, for reading them
if(MSVC)
    target_compile_options(codeman PRIVATE "$<$<CONFIG:Release>:/Zi>")
    target_link_options(codeman PRIVATE "$<$<CONFIG:Release>:/DEBUG;/OPT:REF;/OPT:ICF>")
endif()

if(CODEMAN_STATIC_RUNTIME AND NOT APPLE AND NOT MSVC)
    target_link_options(codeman PRIVATE -static-libstdc++ -static-libgcc)
endif()

# --- Where things go ---
if(APPLE)
    set(cm_contents "CodeMan.app/Contents")
    set(cm_bin "${cm_contents}/MacOS")
    set(cm_doc "${cm_contents}/Resources")
    set(cm_tools "${cm_contents}/Resources/tools")
    configure_file("${PROJECT_SOURCE_DIR}/packaging/macos/Info.plist.in" "${CMAKE_BINARY_DIR}/Info.plist" @ONLY)
    install(FILES "${CMAKE_BINARY_DIR}/Info.plist" DESTINATION "${cm_contents}" COMPONENT codeman)
    install(FILES "${CM_ICONS_DIR}/codeman.icns" DESTINATION "${cm_contents}/Resources" COMPONENT codeman)
elseif(WIN32)
    set(cm_bin .)
    set(cm_doc .)
    set(cm_tools tools)
else()
    set(cm_bin "${CMAKE_INSTALL_BINDIR}")
    set(cm_doc "${CMAKE_INSTALL_DATAROOTDIR}/doc/codeman")
    # Always lib, not CMAKE_INSTALL_LIBDIR (lib64 on some systems): it's where the app looks (defaultBundledToolsRoot)
    set(cm_tools "lib/codeman/tools")
    install(FILES "${PROJECT_SOURCE_DIR}/packaging/linux/${CM_APP_ID}.desktop"
            DESTINATION "${CMAKE_INSTALL_DATAROOTDIR}/applications" COMPONENT codeman)
    # The day it's configured, or SOURCE_DATE_EPOCH's for a reproducible build
    string(TIMESTAMP CM_RELEASE_DATE "%Y-%m-%d" UTC)
    configure_file("${PROJECT_SOURCE_DIR}/packaging/linux/${CM_APP_ID}.metainfo.xml.in"
                   "${CMAKE_BINARY_DIR}/${CM_APP_ID}.metainfo.xml" @ONLY)
    install(FILES "${CMAKE_BINARY_DIR}/${CM_APP_ID}.metainfo.xml" DESTINATION "${CMAKE_INSTALL_DATAROOTDIR}/metainfo" COMPONENT codeman)
    foreach(size IN LISTS CM_ICON_SIZES)
        install(FILES "${CM_ICONS_DIR}/${size}.png" RENAME "${CM_APP_ID}.png"
                DESTINATION "${CMAKE_INSTALL_DATAROOTDIR}/icons/hicolor/${size}x${size}/apps" COMPONENT codeman)
    endforeach()
    install(FILES "${PROJECT_SOURCE_DIR}/packaging/codeman.svg" RENAME "${CM_APP_ID}.svg"
            DESTINATION "${CMAKE_INSTALL_DATAROOTDIR}/icons/hicolor/scalable/apps" COMPONENT codeman)
endif()

install(TARGETS codeman RUNTIME DESTINATION "${cm_bin}" COMPONENT codeman)

# --- Licenses: CodeMan's, the notices, and each built-in project's own text ---
# WiX shows the license on its first page, and wants a .txt or .rtf
configure_file("${PROJECT_SOURCE_DIR}/LICENSE" "${CMAKE_BINARY_DIR}/LICENSE.txt" COPYONLY)
install(FILES "${CMAKE_BINARY_DIR}/LICENSE.txt" "${PROJECT_SOURCE_DIR}/THIRD_PARTY_NOTICES.md" DESTINATION "${cm_doc}" COMPONENT codeman)

# cm_install_license(<name> <file>): <file> becomes licenses/<name>.txt; a missing one fails the configure, so a
# package never goes out without it
function(cm_install_license name file)
    if(NOT EXISTS "${file}")
        message(FATAL_ERROR "No license text for ${name} at ${file}")
    endif()
    install(FILES "${file}" RENAME "${name}.txt" DESTINATION "${cm_doc}/licenses" COMPONENT codeman)
endfunction()

foreach(dep tmuikit treesitter treesitter_c treesitter_cpp treesitter_cmake treesitter_java treesitter_kotlin
            libvterm pcre2 efsw miniz json sdl3 freetype lunasvg rmlui stb)
    FetchContent_GetProperties(${dep})
    if(NOT ${dep}_SOURCE_DIR)
        message(FATAL_ERROR "Packaging: no source folder for ${dep}")
    endif()
    set(dir "${${dep}_SOURCE_DIR}")
    if(dep STREQUAL "pcre2")
        set(file "${dir}/LICENCE.md")
    elseif(dep STREQUAL "json")
        set(file "${dir}/LICENSE.MIT")
    elseif(dep STREQUAL "freetype")
        set(file "${dir}/docs/FTL.TXT")
    else()
        file(GLOB file LIST_DIRECTORIES false "${dir}/LICENSE" "${dir}/LICENSE.txt" "${dir}/LICENSE.TXT" "${dir}/LICENSE.md")
        list(GET file 0 file)
    endif()
    string(REPLACE "_" "-" name "${dep}")
    string(REPLACE "treesitter" "tree-sitter" name "${name}")
    string(REPLACE "tmuikit" "Tm-UI-Kit-Cpp" name "${name}")
    cm_install_license(${name} "${file}")
endforeach()
cm_install_license(plutovg "${lunasvg_SOURCE_DIR}/plutovg/LICENSE")
file(GLOB cm_asset_licenses "${tmuikit_SOURCE_DIR}/assets/licenses/*.txt")
install(FILES ${cm_asset_licenses} DESTINATION "${cm_doc}/licenses" COMPONENT codeman)
if(CM_WASMTIME_LICENSE)
    cm_install_license(wasmtime "${CM_WASMTIME_LICENSE}")
endif()

# --- The full package's tools ---
if(CODEMAN_BUNDLE_TOOLS)
    set(cm_bundle_args "-DJDK=${CODEMAN_TOOLS_JDK}")
    if(CODEMAN_TOOLS_PLATFORM)
        list(APPEND cm_bundle_args "-DPLATFORM=${CODEMAN_TOOLS_PLATFORM}")
    endif()
    if(CODEMAN_TOOLS_ONLY)
        list(JOIN CODEMAN_TOOLS_ONLY "," only)
        list(APPEND cm_bundle_args "-DONLY=${only}")
    endif()
    list(JOIN cm_bundle_args "\" \"" cm_bundle_args)
    install(CODE "
        message(STATUS \"Bundling tools in ${cm_tools}\")
        execute_process(COMMAND \"${CMAKE_COMMAND}\" \"-DOUT=\$ENV{DESTDIR}\${CMAKE_INSTALL_PREFIX}/${cm_tools}\"
                                \"${cm_bundle_args}\" \"-DDOWNLOADS=${CODEMAN_TOOLS_DOWNLOADS}\"
                                -P \"${PROJECT_SOURCE_DIR}/cmake/BundleTools.cmake\"
                        COMMAND_ERROR_IS_FATAL ANY)" COMPONENT codeman)
endif()

# --- Packages ---
if(WIN32)
    if(CMAKE_GENERATOR_PLATFORM STREQUAL "ARM64" OR CMAKE_SYSTEM_PROCESSOR MATCHES "^(ARM64|arm64|aarch64)$")
        set(cm_platform windows-arm64)
    else()
        set(cm_platform windows-x86_64)
    endif()
elseif(APPLE)
    if(CMAKE_OSX_ARCHITECTURES MATCHES ";")
        set(cm_platform macos-universal)
    elseif(CMAKE_OSX_ARCHITECTURES MATCHES "x86_64" OR (NOT CMAKE_OSX_ARCHITECTURES AND CMAKE_SYSTEM_PROCESSOR STREQUAL "x86_64"))
        set(cm_platform macos-x86_64)
    else()
        set(cm_platform macos-arm64)
    endif()
elseif(CMAKE_SYSTEM_PROCESSOR MATCHES "^(aarch64|arm64)$")
    set(cm_platform linux-arm64)
else()
    set(cm_platform linux-x86_64)
endif()
# A full package holds one platform's tools, so a universal app's full package is named for its tools
if(CODEMAN_BUNDLE_TOOLS AND CODEMAN_TOOLS_PLATFORM)
    set(cm_platform "${CODEMAN_TOOLS_PLATFORM}")
endif()

set(CPACK_PACKAGE_NAME CodeMan)
set(CPACK_PACKAGE_VENDOR Mr0btain)
set(CPACK_PACKAGE_VERSION "${PROJECT_VERSION}")
set(CPACK_PACKAGE_DESCRIPTION_SUMMARY "An IDE for C, C++, Java and Kotlin")
set(CPACK_PACKAGE_INSTALL_DIRECTORY CodeMan)
set(CPACK_PACKAGE_HOMEPAGE_URL "${CODEMAN_HOMEPAGE}")
set(CPACK_RESOURCE_FILE_LICENSE "${CMAKE_BINARY_DIR}/LICENSE.txt")
if(CODEMAN_BUNDLE_TOOLS)
    set(CPACK_PACKAGE_FILE_NAME "codeman-full-${PROJECT_VERSION}-${cm_platform}")
else()
    set(CPACK_PACKAGE_FILE_NAME "codeman-${PROJECT_VERSION}-${cm_platform}")
endif()
set(CPACK_STRIP_FILES ON)
set(CPACK_INSTALL_CMAKE_PROJECTS "${CMAKE_BINARY_DIR};CodeMan;codeman;/")
# Signs what's installed before it's packed, when the environment holds the keys (packaging/sign.cmake)
set(CPACK_PRE_BUILD_SCRIPTS "${PROJECT_SOURCE_DIR}/packaging/sign.cmake")
set(CPACK_CODEMAN_SOURCE_DIR "${PROJECT_SOURCE_DIR}")

if(WIN32)
    set(CPACK_GENERATOR WIX ZIP)
    set(CPACK_WIX_VERSION 4)
    # Never changes: it's how Windows knows a new CodeMan replaces the one installed
    set(CPACK_WIX_UPGRADE_GUID "D8B095FF-8702-4576-AB91-8B60FFBCBB4C")
    set(CPACK_WIX_PRODUCT_ICON "${CM_ICONS_DIR}/codeman.ico")
    set(CPACK_WIX_PROGRAM_MENU_FOLDER .)
    set(CPACK_PACKAGE_EXECUTABLES codeman CodeMan)
    if(cm_platform STREQUAL "windows-arm64")
        set(CPACK_WIX_ARCHITECTURE arm64)
    endif()
elseif(APPLE)
    set(CPACK_GENERATOR DragNDrop)
    set(CPACK_DMG_VOLUME_NAME CodeMan)
    set(CPACK_DMG_FORMAT ULFO)
else()
    set(CPACK_GENERATOR TGZ)
endif()

include(CPack)
