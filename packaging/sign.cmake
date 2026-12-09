# Run by CPack (CPACK_PRE_BUILD_SCRIPTS) after it installs into its staging folder and before it packs it: signs
# what's there, when the environment holds the keys. Without them it does nothing, so local and pull request builds
# make unsigned packages. The package itself (the .dmg, the MSI) is signed after CPack, by CI.
#
# macOS:   CODEMAN_MACOS_SIGN_IDENTITY, a "Developer ID Application: ..." identity in the keychain. Every Mach-O file
#          in the bundle (the full package's tools too) is signed with the hardened runtime, then the bundle,
#          with packaging/macos/entitlements.plist.
# Windows: CODEMAN_WINDOWS_SIGN_PFX and CODEMAN_WINDOWS_SIGN_PASSWORD, a code signing certificate; signtool signs
#          codeman.exe.

set(staging "${CPACK_TEMPORARY_INSTALL_DIRECTORY}")

if(CMAKE_HOST_APPLE AND DEFINED ENV{CODEMAN_MACOS_SIGN_IDENTITY} AND NOT "$ENV{CODEMAN_MACOS_SIGN_IDENTITY}" STREQUAL "")
    file(GLOB_RECURSE apps LIST_DIRECTORIES true "${staging}/*.app")
    list(FILTER apps INCLUDE REGEX "/CodeMan\\.app$")
    if(NOT apps)
        message(FATAL_ERROR "sign.cmake: no CodeMan.app in ${staging}")
    endif()
    list(GET apps 0 app)
    set(sign codesign --force --timestamp --options runtime
             --entitlements "${CPACK_CODEMAN_SOURCE_DIR}/packaging/macos/entitlements.plist"
             --sign "$ENV{CODEMAN_MACOS_SIGN_IDENTITY}")
    # Mach-O files by their first four bytes (thin 32 or 64 bit, either byte order, and universal)
    file(GLOB_RECURSE files LIST_DIRECTORIES false "${app}/*")
    set(machO "")
    foreach(file IN LISTS files)
        if(IS_SYMLINK "${file}")
            continue()
        endif()
        file(READ "${file}" magic LIMIT 4 HEX)
        if(magic MATCHES "^(feedface|feedfacf|cefaedfe|cffaedfe|cafebabe)$")
            # cafebabe is a universal binary, and also a Java class file: those are never signed
            if(magic STREQUAL "cafebabe" AND file MATCHES "\\.class$")
                continue()
            endif()
            list(APPEND machO "${file}")
        endif()
    endforeach()
    # Each file, then the bundle, which seals them
    foreach(file IN LISTS machO)
        execute_process(COMMAND ${sign} "${file}" COMMAND_ERROR_IS_FATAL ANY)
    endforeach()
    execute_process(COMMAND ${sign} "${app}" COMMAND_ERROR_IS_FATAL ANY)
    execute_process(COMMAND codesign --verify --deep --strict "${app}" COMMAND_ERROR_IS_FATAL ANY)
    list(LENGTH machO count)
    message(STATUS "Signed ${app} and ${count} programs and libraries in it")
elseif(CMAKE_HOST_WIN32 AND DEFINED ENV{CODEMAN_WINDOWS_SIGN_PFX} AND NOT "$ENV{CODEMAN_WINDOWS_SIGN_PFX}" STREQUAL "")
    file(GLOB_RECURSE exes LIST_DIRECTORIES false "${staging}/codeman.exe")
    if(NOT exes)
        message(FATAL_ERROR "sign.cmake: no codeman.exe in ${staging}")
    endif()
    find_program(signtool signtool REQUIRED)
    foreach(exe IN LISTS exes)
        execute_process(COMMAND "${signtool}" sign /fd SHA256 /td SHA256 /tr http://timestamp.digicert.com
                                /f "$ENV{CODEMAN_WINDOWS_SIGN_PFX}" /p "$ENV{CODEMAN_WINDOWS_SIGN_PASSWORD}" "${exe}"
                        COMMAND_ERROR_IS_FATAL ANY)
    endforeach()
endif()
