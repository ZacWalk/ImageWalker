cmake_minimum_required(VERSION 3.28)

project(imagewalker-all
        DESCRIPTION "Standalone ImageWalker applications with shared imaging sources"
        LANGUAGES C CXX)

if(WIN32)
    if(NOT MSVC)
        message(FATAL_ERROR "ImageWalker builds with MSVC on Windows.")
    endif()
    if(NOT MSVC_CXX_ARCHITECTURE_ID MATCHES "^(X86|x64)$")
        message(FATAL_ERROR "ImageWalker builds for x86 or x64, not ${MSVC_CXX_ARCHITECTURE_ID}.")
    endif()
elseif(NOT CMAKE_SYSTEM_NAME STREQUAL "Linux" AND NOT APPLE)
    message(FATAL_ERROR "ImageWalker builds with MSVC on Windows, and ImageWalker 3.0 on Linux and macOS.")
endif()

option(IW_BUILD_10_ONLY "Build just the Windows SDK edition, ImageWalker 1.0" OFF)
if(IW_BUILD_10_ONLY AND NOT WIN32)
    message(FATAL_ERROR "ImageWalker 1.0 is a Windows application; IW_BUILD_10_ONLY needs Windows.")
endif()
if(WIN32 AND NOT IW_BUILD_10_ONLY)
    find_path(IW_ATL_INCLUDE_DIR atlbase.h HINTS ENV INCLUDE)
    if(NOT IW_ATL_INCLUDE_DIR)
        message(FATAL_ERROR "The 2.x apps require ATL. Add Microsoft.VisualStudio.Component.VC.ATL or use IW_BUILD_10_ONLY for 1.0.")
    endif()
endif()

list(APPEND CMAKE_MODULE_PATH "${CMAKE_CURRENT_SOURCE_DIR}/cmake")

# Release builds are compiled for speed. The presets build RelWithDebInfo, which keeps the PDBs
# the crash reporter needs, so it is the release configuration - but CMake's RelWithDebInfo
# downgrades /O2's implied /Ob2 to /Ob1, which limits inlining to functions the source marked
# inline. Replaced rather than appended, since appending /Ob2 leaves both on the command line and
# every compile then reports D9025, and here, before anything is added, so every app, the shared
# imaging sources and every library fetched or vendored below inline fully. GCC's Release keeps
# CMake's -O3.
if(MSVC)
    foreach(lang C CXX)
        string(REPLACE "/Ob1" "/Ob2" CMAKE_${lang}_FLAGS_RELWITHDEBINFO "${CMAKE_${lang}_FLAGS_RELWITHDEBINFO}")
    endforeach()
else()
    # A Debug build checks the standard library's preconditions - an index past the end, a clamp
    # whose bounds have crossed - as MSVC's Debug library does.
    add_compile_definitions($<$<CONFIG:Debug>:_GLIBCXX_ASSERTIONS>)
endif()

set(CMAKE_C_STANDARD 17)
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)
set_property(GLOBAL PROPERTY USE_FOLDERS ON)
enable_testing()

if(WIN32)
# The Store build of PowerShell lives under a version-stamped MSIX directory,
# so a cached path stops existing as soon as pwsh updates. Drop a stale entry
# and prefer the stable per-machine install over that alias.

# Static CRT: these exes are meant to be dropped in a folder and run.
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")

add_executable(imagewalker_test_windows tests/native-test-windows.cpp)
target_include_directories(imagewalker_test_windows PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/include")
target_compile_options(imagewalker_test_windows PRIVATE /EHsc /W4)
target_link_libraries(imagewalker_test_windows PRIVATE comctl32)
add_test(NAME imagewalker-test-windows COMMAND imagewalker_test_windows)
set_tests_properties(imagewalker-test-windows PROPERTIES TIMEOUT 30
    LABELS "iw10;iw20;iw22;iw23;headless")

# Safe to share between the debug and release build trees: the debug exes carry
# a 'd' suffix, so the two configurations never write the same file.
set(IW_OUTPUT_DIR "${CMAKE_CURRENT_SOURCE_DIR}/exe" CACHE PATH
    "Directory the imagewalker<ver>[d].exe files are written to")
else()
# The executable keeps its settings, logs and test fixtures beside itself, so on Linux it stays in
# its own build tree, apart from the Windows executables and their files in exe/.
set(IW_OUTPUT_DIR "${CMAKE_BINARY_DIR}/exe" CACHE PATH
    "Directory the imagewalker30[d] executable is written to")
endif()

# Keep dependency outputs in each preset's own build tree.
set(CMAKE_ARCHIVE_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/lib" CACHE PATH "" FORCE)
set(CMAKE_LIBRARY_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/lib" CACHE PATH "" FORCE)
set(CMAKE_RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/bin" CACHE PATH "" FORCE)

# libdesktop's pf and platform layers are consumed by the shared imaging headers. Declare
# the dependency before any consumer targets so their public usage
# requirements, including include paths, remain target-owned. libdesktop's and libfiles' pins
# are in cmake/dd-dependencies.json. A sibling ../libdesktop or ../libfiles checkout is built in
# its place when there is one, so a local edit there reaches this build at once; CI and the
# shipping build use the pins.
include(FetchContent)
option(DD_SIBLINGS "Build a dependency from the sibling checkout its declaration names, where one exists" ON)
include("${CMAKE_CURRENT_SOURCE_DIR}/cmake/dependencies.cmake")
set(IW_DEPENDENCIES "${CMAKE_CURRENT_SOURCE_DIR}/cmake/dd-dependencies.json")
find_package(Git REQUIRED)

if(NOT WIN32)
    # On Linux only ImageWalker 3.0 is built: add third-party (libfiles) before libdesktop so libdesktop's
    # JPEG loader links libfiles' static libjpeg-turbo instead of dlopen'ing a system libjpeg.so.*.
    set(CMAKE_FOLDER "third-party")
    add_subdirectory(third-party)
    unset(CMAKE_FOLDER)
    set(LIBDESKTOP_JPEG_TARGET "libfiles::jpeg" CACHE STRING
        "Static libjpeg target supplied to libdesktop-platform" FORCE)
endif()

if(NOT IW_BUILD_10_ONLY)
dd_dependency_arguments("${IW_DEPENDENCIES}" libdesktop IW_LIBDESKTOP_ACQUISITION)
FetchContent_Declare(libdesktop ${IW_LIBDESKTOP_ACQUISITION} EXCLUDE_FROM_ALL)
FetchContent_MakeAvailable(libdesktop)

# lib64, the Commodore 64 emulator ImageWalker 3.0 shares with Diffractor: its core and, over libdesktop, which is
# why it comes after it, its host library - the machine run live and SID tunes rendered. Its pin is in
# cmake/dd-dependencies.json, and a sibling ../lib64 checkout is built in its place as libdesktop's is.
dd_dependency_arguments("${IW_DEPENDENCIES}" lib64 IW_LIB64_ACQUISITION)
FetchContent_Declare(lib64 ${IW_LIB64_ACQUISITION} EXCLUDE_FROM_ALL)
FetchContent_MakeAvailable(lib64)

if(WIN32)
# Settings shared by the 2.x WTL app targets.
add_library(iw_flags INTERFACE)
add_library(iw::flags ALIAS iw_flags)
target_compile_features(iw_flags INTERFACE cxx_std_20)
# /std:c++20 turns /permissive- on. These sources are 2005-era ATL/WTL and rely
# throughout on the old dependent-name lookup, so turn it back off rather than
# rewrite ~1100 inherited-member references.
# Dependency recipes can replace cached CMAKE_CXX_FLAGS; keep destructor
# unwinding explicit rather than relying on the compiler's default flags.
# Codec callbacks that unwind through C frames are compiled in the shared
# application-owned imaging objects, which select /EHs independently of the
# historical application targets.
target_compile_options(iw_flags INTERFACE
    /EHsc
    /bigobj
    /permissive /Zc:__cplusplus /utf-8 /W4 /MP
    /wd4996  # the 1998-era CRT calls are being ported, not rewritten
    # /W4 additions that are inherent to this codebase rather than defects:
    /wd4100  # unreferenced formal parameter - every WTL message handler takes
             # (UINT, WPARAM, LPARAM, BOOL&) whether or not it uses them. 3897 sites.
    /wd4239  # non-const reference bound to a temporary - the ATL idiom that
             # /permissive exists to allow here. Turning it off would mean
             # /permissive-, which costs ~1100 errors.
    /wd4131  # old-style declarator - only the vendored BSD regex C sources.
)
# Optimised builds keep their PDBs: the crash reporter is useless without them.
# Not $<CONFIG:Release> -- no preset produces a config by that name, so those
# generator expressions never fired and /OPT:REF was never applied.
target_compile_options(iw_flags INTERFACE $<$<NOT:$<CONFIG:Debug>>:/Zi>)
target_link_options(iw_flags INTERFACE $<$<NOT:$<CONFIG:Debug>>:/DEBUG /OPT:REF /OPT:ICF /INCREMENTAL:NO>)
target_compile_definitions(iw_flags INTERFACE
    STRICT
    _CRT_SECURE_NO_WARNINGS
    _WINSOCK_DEPRECATED_NO_WARNINGS
    WINVER=0x0601 _WIN32_WINNT=0x0601 _WIN32_IE=0x0A00
)
target_link_options(iw_flags INTERFACE /SUBSYSTEM:WINDOWS,6.01)
target_include_directories(iw_flags INTERFACE "${CMAKE_CURRENT_SOURCE_DIR}/include")
target_include_directories(iw_flags INTERFACE "${CMAKE_CURRENT_SOURCE_DIR}/include/core")
target_include_directories(iw_flags INTERFACE "${CMAKE_CURRENT_SOURCE_DIR}/include/wtl")
target_link_libraries(iw_flags INTERFACE
    comctl32 shlwapi gdi32 user32 ole32 oleaut32 uuid advapi32 shell32 comdlg32 winspool htmlhelp
    dbghelp version)  # iw/crashreport.h
endif()
endif()

if(WIN32)
    # Keeps the ~100 third-party targets out of the way in the VS solution tree.
    set(CMAKE_FOLDER "third-party")
    add_subdirectory(third-party)
    unset(CMAKE_FOLDER)
endif()

if(IW_BUILD_10_ONLY)
    set(IW_VERSIONS 10)
else()
    include("${CMAKE_CURRENT_SOURCE_DIR}/cmake/imagewalker-imaging.cmake")
    if(WIN32)
        set(IW_VERSIONS 10 20 22 23 30)
    else()
        # The preserved releases are Win32 SDK and ATL/WTL applications; Linux builds ImageWalker 3.0.
        set(IW_VERSIONS 30)
    endif()
endif()

foreach(ver IN LISTS IW_VERSIONS)
    if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/src${ver}/CMakeLists.txt")
        add_subdirectory(src${ver})
    endif()
endforeach()

# One place decides what lands in exe/, so the naming cannot drift per app:
# imagewalker<ver>.exe for release, imagewalker<ver>d.exe for debug. The apps
# derive their .ini and .log names from the exe, so a debug and a release build
# in the same directory keep separate settings and separate logs.
foreach(ver IN LISTS IW_VERSIONS)
    if(TARGET imagewalker${ver})
        # The WTL editions use /permissive for legacy lookup, which MSVC cannot
        # use to scan C++ modules. These targets use headers only.
        if(ver MATCHES "^2[023]$")
            set_property(TARGET imagewalker${ver} PROPERTY CXX_SCAN_FOR_MODULES OFF)
        endif()
        # Application-scoped test runs include the shared imaging checks; make
        # their executable a build dependency so a focused run is never
        # reported as "not run" merely because it was not selected as a build
        # target.
        if(TARGET imagewalker_imaging_tests AND NOT ver EQUAL 10)
            add_dependencies(imagewalker${ver} imagewalker_imaging_tests)
        endif()
        set_target_properties(imagewalker${ver} PROPERTIES
            OUTPUT_NAME "imagewalker${ver}"
            DEBUG_POSTFIX d
            RUNTIME_OUTPUT_DIRECTORY "${IW_OUTPUT_DIR}")
        if(WIN32)
            set(iw_test_switch /test)
        else()
            set(iw_test_switch --test)
        endif()
        add_test(NAME imagewalker${ver} COMMAND $<TARGET_FILE:imagewalker${ver}> ${iw_test_switch})
        set_tests_properties(imagewalker${ver} PROPERTIES
            WORKING_DIRECTORY "${IW_OUTPUT_DIR}"
            TIMEOUT 120
            RUN_SERIAL TRUE
            LABELS "iw${ver};headless")
    endif()
endforeach()

# Visual Studio generator: open build/vs/imagewalker-all.slnx and just hit F5.
if(CMAKE_GENERATOR MATCHES "Visual Studio")
    if(IW_BUILD_10_ONLY)
        set_property(DIRECTORY PROPERTY VS_STARTUP_PROJECT imagewalker10)
    else()
        set_property(DIRECTORY PROPERTY VS_STARTUP_PROJECT imagewalker30)
    endif()

    foreach(ver IN LISTS IW_VERSIONS)
        if(TARGET imagewalker${ver})
            set_target_properties(imagewalker${ver} PROPERTIES
                VS_DEBUGGER_WORKING_DIRECTORY "${IW_OUTPUT_DIR}")

            # Multi-config generators append the config name to
            # RUNTIME_OUTPUT_DIRECTORY; the per-config property does not, which
            # keeps the exes beside the ones the Ninja trees produce.
            foreach(cfg IN LISTS CMAKE_CONFIGURATION_TYPES)
                string(TOUPPER "${cfg}" cfg_upper)
                set_target_properties(imagewalker${ver} PROPERTIES
                    RUNTIME_OUTPUT_DIRECTORY_${cfg_upper} "${IW_OUTPUT_DIR}")
            endforeach()
        endif()
    endforeach()
endif()

# --- help file --------------------------------------------------------------
# The historical editions embed ImageWalker.chm, which is also written to exe/.
# 3.0 embeds its own topics, which open in the browser on every system
# (src30/CMakeLists.txt); the CHM carries them too, independent of the
# historical topic set.
# hhc.exe from HTML Help Workshop was the historical compiler. Microsoft
# withdrew it, it only ever existed as a 32-bit binary, and the surviving copies
# come from mirrors of unclear provenance, so tools/chmbuild.py writes the CHM
# container directly. Windows' own hh.exe reads the result -- see the notes at
# the top of that script.
find_package(Python3 3.9 REQUIRED COMPONENTS Interpreter)

if(TARGET imagewalker30)
    add_test(NAME imagewalker30-icon COMMAND "${Python3_EXECUTABLE}"
        "${CMAKE_CURRENT_SOURCE_DIR}/tools/test_icon.py")
    set_tests_properties(imagewalker30-icon PROPERTIES LABELS "iw;iw30;headless" TIMEOUT 30)
    # The agent session driven over its pipes, its window drawn out of sight: on Linux without a display, with
    # SDL's offscreen video driver, as the self-test runs (docs/build.md).
    add_test(NAME imagewalker30-mcp COMMAND "${Python3_EXECUTABLE}"
        "${CMAKE_CURRENT_SOURCE_DIR}/tools/test_iw30_mcp.py" $<TARGET_FILE:imagewalker30>)
    set_tests_properties(imagewalker30-mcp PROPERTIES LABELS "iw;iw30;headless" TIMEOUT 300 RUN_SERIAL TRUE)
    # libdesktop's check of the session any of its applications serves, over the screenshots folder in a profile of
    # its own.
    libdesktop_add_agent_test(imagewalker30 NAME imagewalker30-agent
        ARGS "-profile:${CMAKE_CURRENT_BINARY_DIR}/agent-profile" "${CMAKE_CURRENT_SOURCE_DIR}/docs/screenshots"
        LABELS iw iw30 headless)
    if(TEST imagewalker30-agent)
        set_tests_properties(imagewalker30-agent PROPERTIES RUN_SERIAL TRUE)
    endif()
endif()

if(WIN32)
    add_test(NAME help-compiler COMMAND "${Python3_EXECUTABLE}"
        "${CMAKE_CURRENT_SOURCE_DIR}/tools/test_chmbuild.py")
    set_tests_properties(help-compiler PROPERTIES TIMEOUT 120 LABELS headless)
endif()

if(CMAKE_SYSTEM_NAME STREQUAL "Linux" AND TARGET imagewalker30)
    include(cmake/DebianPackage.cmake)
endif()

set(IW_HELP_DIR "${CMAKE_CURRENT_SOURCE_DIR}/Help")
set(IW_HELP_PROJECT "${IW_HELP_DIR}/imagewalker.hhp")
set(IW_HELP_OUTPUT "${IW_OUTPUT_DIR}/ImageWalker.chm")

if(NOT WIN32)
    # Linux has no HTML Help, and only 3.0 builds there.
elseif(Python3_Interpreter_FOUND AND EXISTS "${IW_HELP_PROJECT}")
    file(GLOB IW_HELP_SOURCES CONFIGURE_DEPENDS
        "${IW_HELP_DIR}/*.html" "${IW_HELP_DIR}/*.hhc" "${IW_HELP_DIR}/*.hhk"
        "${IW_HELP_DIR}/*.css"  "${IW_HELP_DIR}/images/*")

    # Both build trees write this one path. That is normally a trap - each tree
    # believes its own output is current while the other overwrote it - but the
    # help file has no per-configuration content, so the worst case is a
    # redundant recompile of a file that comes out identical either way.
    add_custom_command(
        OUTPUT "${IW_HELP_OUTPUT}"
        COMMAND "${Python3_EXECUTABLE}"
                "${CMAKE_CURRENT_SOURCE_DIR}/tools/chmbuild.py"
                "${IW_HELP_PROJECT}" --strict -o "${IW_HELP_OUTPUT}"
        # helpids.h is the [MAP] section: the context IDs the apps are compiled
        # against and the ones baked into the help file have to come from the
        # same edit, or F1 opens the wrong topic.
        DEPENDS "${IW_HELP_PROJECT}"
                "${CMAKE_CURRENT_SOURCE_DIR}/tools/chmbuild.py"
                "${CMAKE_CURRENT_SOURCE_DIR}/include/iw/helpids.h"
                ${IW_HELP_SOURCES}
        COMMENT "Compiling ImageWalker.chm"
        VERBATIM)

    add_custom_target(iw_help ALL DEPENDS "${IW_HELP_OUTPUT}")
    set_target_properties(iw_help PROPERTIES FOLDER "help")
    # Each executable embeds the help file and writes it out before showing it
    # (include/core/help_file.h): a .chm extracted from a downloaded zip, or on a
    # network share, opens with blank pages. The resource compiler finds the file
    # on this include path, and the script recompiles whenever the file changes.
    # IW_EMBED_HELP is a property of each script rather than an RC-only target
    # definition, because Visual Studio generators give the resource compiler the
    # C++ definitions instead.
    foreach(ver IN LISTS IW_VERSIONS)
        if(TARGET imagewalker${ver} AND NOT ver EQUAL 30)
            add_dependencies(imagewalker${ver} iw_help)
            target_include_directories(imagewalker${ver} PRIVATE
                "$<$<COMPILE_LANGUAGE:RC>:${IW_OUTPUT_DIR}>")
            get_target_property(iw_sources imagewalker${ver} SOURCES)
            get_target_property(iw_source_dir imagewalker${ver} SOURCE_DIR)
            foreach(iw_source IN LISTS iw_sources)
                if(iw_source MATCHES "\\.rc$")
                    cmake_path(ABSOLUTE_PATH iw_source BASE_DIRECTORY "${iw_source_dir}")
                    set_property(SOURCE "${iw_source}" TARGET_DIRECTORY imagewalker${ver}
                        APPEND PROPERTY COMPILE_DEFINITIONS IW_EMBED_HELP)
                    set_property(SOURCE "${iw_source}" TARGET_DIRECTORY imagewalker${ver}
                        APPEND PROPERTY OBJECT_DEPENDS "${IW_HELP_OUTPUT}")
                    if(EXISTS "${iw_source_dir}/Res/ImageWalker.ico")
                        set_property(SOURCE "${iw_source}" TARGET_DIRECTORY imagewalker${ver}
                            APPEND PROPERTY OBJECT_DEPENDS "${iw_source_dir}/Res/ImageWalker.ico")
                    endif()
                endif()
            endforeach()
        endif()
    endforeach()
    add_custom_target(iw_check_help
        COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tools/test_chmbuild.py"
        COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tools/checkhelp.py"
        COMMAND "${Python3_EXECUTABLE}" "${CMAKE_CURRENT_SOURCE_DIR}/tools/chmbuild.py"
            "${IW_HELP_PROJECT}" --strict -o "${IW_HELP_OUTPUT}"
        WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
        VERBATIM)
    set_target_properties(iw_check_help PROPERTIES FOLDER "help")
else()
    # Not fatal: the apps run without a help file, they just cannot show it.
    message(STATUS "Help file not built (Python 3.9+ required); the executables will carry no help")
endif()
