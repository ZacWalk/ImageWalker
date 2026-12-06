include(FetchContent)

# Several of these projects predate CMP0077, so their option() calls would wipe the
# settings below. NEW makes option() defer to the variables we set here.
set(CMAKE_POLICY_DEFAULT_CMP0077 NEW)
# Likewise CMP0091: without NEW, CMAKE_MSVC_RUNTIME_LIBRARY is ignored and these
# libraries silently build against the dynamic CRT.
set(CMAKE_POLICY_DEFAULT_CMP0091 NEW)

# Every dependency is fetched and built from source, static, no tools/tests/docs. libfiles is
# pinned by commit and FFmpeg's and libopenmpt's archives by SHA-256 in cmake/dd-dependencies.json;
# each of the others is the archive of its release tag - the tag's tree - or the release tarball,
# pinned by SHA-256 here.
set(BUILD_SHARED_LIBS OFF)
set(BUILD_TESTING OFF)

set(IW_HUNSPELL_VERSION 1.7.6)

# ------------------------------------------------------------------ libfiles
# libfiles, the file library ImageWalker shares with Diffractor, builds the codecs both use, each
# pinned by SHA-256 in its own manifest: libjpeg-turbo, with its SIMD and the libjpeg 8 API, libpng
# over zlib-ng built zlib-compatible, libwebp, and - for ImageWalker 3.0 - HEIF/AVIF, JPEG XL and
# camera raw, matching Diffractor's format parity. A sibling checkout at ../libfiles is built instead
# of the pin when one exists, whatever its HEAD; CI and a fresh clone build the pin.
if(IW_BUILD_10_ONLY)
    set(LIBFILES_HEIF OFF)
    set(LIBFILES_JXL OFF)
    set(LIBFILES_RAW OFF)
else()
    set(LIBFILES_HEIF ON)
    set(LIBFILES_JXL ON)
    set(LIBFILES_RAW ON)
endif()
set(LIBFILES_GIF ON)
set(LIBFILES_TIFF ON)
dd_dependency_arguments("${IW_DEPENDENCIES}" libfiles IW_LIBFILES_ACQUISITION)
FetchContent_Declare(libfiles ${IW_LIBFILES_ACQUISITION}
    SYSTEM
    EXCLUDE_FROM_ALL)
FetchContent_MakeAvailable(libfiles)

add_library(iw::zlib ALIAS libfiles-zlib)
add_library(iw::jpeg ALIAS libfiles-jpeg)
add_library(iw::png  ALIAS libfiles-png)
add_library(iw::webp ALIAS libfiles-webp)
add_library(iw::gif ALIAS libfiles-gif)
add_library(iw::tiff ALIAS libfiles-tiff)

if(IW_BUILD_10_ONLY)
    add_custom_target(third_party DEPENDS libfiles::libfiles)
    return()
endif()

if(NOT WIN32)
    # Hunspell serves only the 2.x releases, which are Windows applications.
    include(FFmpeg.cmake)
    include(openmpt.cmake)
    add_custom_target(third_party
        DEPENDS libfiles-zlib libfiles-jpeg libfiles-png libfiles-webp libfiles-gif tiff iw_ffmpeg_build)
    return()
endif()

# ------------------------------------------------------------------ hunspell
# Replaces the myspell fork 2.31 vendored. It reads the same .aff/.dic files,
# which is why exe/dic carries over unchanged.
FetchContent_Declare(hunspell
    URL      https://github.com/hunspell/hunspell/releases/download/v${IW_HUNSPELL_VERSION}/hunspell-${IW_HUNSPELL_VERSION}.tar.gz
    URL_HASH SHA256=9c650ace31d4d8cc1da925a9507c3de1d50f1a54857af2f72429f517d5d53467
    DOWNLOAD_EXTRACT_TIMESTAMP FALSE
    PATCH_COMMAND ${CMAKE_COMMAND} -E copy_if_different
                  "${CMAKE_CURRENT_SOURCE_DIR}/patches/hunspell-CMakeLists.txt" CMakeLists.txt
    EXCLUDE_FROM_ALL)
FetchContent_MakeAvailable(hunspell)
add_library(iw::hunspell ALIAS hunspell)

include(FFmpeg.cmake)
include(openmpt.cmake)

# ---------------------------------------------------------------------------
add_custom_target(third_party
    DEPENDS libfiles-zlib libfiles-jpeg libfiles-png libfiles-webp libfiles-gif tiff hunspell)
