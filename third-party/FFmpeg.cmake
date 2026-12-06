# Only 3.0's media player and editor use FFmpeg. Use upstream configure/make so the
# chosen components (including their indirect dependencies) stay upstream's.
include(ExternalProject)
include(FetchContent)

dd_dependency_arguments("${IW_DEPENDENCIES}" ffmpeg IW_FFMPEG_ACQUISITION)
FetchContent_Declare(iw_ffmpeg_source ${IW_FFMPEG_ACQUISITION} SOURCE_SUBDIR no-cmake-project)
FetchContent_MakeAvailable(iw_ffmpeg_source)

set(_ff_script "${CMAKE_CURRENT_LIST_DIR}/configure-ffmpeg.sh")

if(NOT WIN32)
    # configure runs in its build tree. The script is copied with LF line endings, which a Windows
    # checkout shared with WSL does not give it, and the compiler is the one CMake uses.
    # Describe libfiles' static zlib-ng via pkg-config so FFmpeg's MOV/Matroska demuxers share it
    # instead of either omitting zlib support or pulling a second copy.
    set(_ff_build "${CMAKE_CURRENT_BINARY_DIR}/ffmpeg-linux")
    set(_ff_pkgconfig "${CMAKE_CURRENT_BINARY_DIR}/ffmpeg-pkgconfig")
    set(_ff_linux_script "${CMAKE_CURRENT_BINARY_DIR}/configure-ffmpeg.sh")
    configure_file("${_ff_script}" "${_ff_linux_script}" @ONLY NEWLINE_STYLE UNIX)
    file(GENERATE OUTPUT "${_ff_pkgconfig}/zlib.pc" CONTENT
        "Name: zlib\nDescription: Vendored libfiles zlib-ng\nVersion: 1.3.1\nCflags: -I$<JOIN:$<TARGET_PROPERTY:libfiles-zlib,INTERFACE_INCLUDE_DIRECTORIES>, -I>\nLibs: -L$<TARGET_FILE_DIR:libfiles-zlib> -llibfiles-zlib\n")
    find_program(IW_MAKE make REQUIRED)
    set(_ff_libs avformat avcodec swresample swscale avutil)
    list(TRANSFORM _ff_libs REPLACE "^(.+)$" "${_ff_build}/lib\\1/lib\\1.a" OUTPUT_VARIABLE _ff_archives)
    ExternalProject_Add(iw_ffmpeg_build
        SOURCE_DIR "${iw_ffmpeg_source_SOURCE_DIR}"
        BINARY_DIR "${_ff_build}"
        DOWNLOAD_COMMAND "" UPDATE_COMMAND "" PATCH_COMMAND ""
        CONFIGURE_COMMAND "${CMAKE_COMMAND}" -E env "PKG_CONFIG_PATH=${_ff_pkgconfig}"
            sh "${_ff_linux_script}" linux <SOURCE_DIR> "${CMAKE_C_COMPILER}"
        BUILD_COMMAND "${IW_MAKE}" -j6
        INSTALL_COMMAND ""
        BUILD_BYPRODUCTS ${_ff_archives}
        EXCLUDE_FROM_ALL TRUE)
    add_dependencies(iw_ffmpeg_build libfiles-zlib)
    ExternalProject_Add_StepDependencies(iw_ffmpeg_build configure "${_ff_script}")

    find_package(Threads REQUIRED)
    add_library(iw_ffmpeg INTERFACE)
    add_dependencies(iw_ffmpeg iw_ffmpeg_build)
    target_include_directories(iw_ffmpeg SYSTEM INTERFACE "${_ff_build}" "${iw_ffmpeg_source_SOURCE_DIR}")
    if(APPLE)
        # Apple's ld64 rescans static archives automatically and rejects GNU ld's --start-group/--end-group.
        target_link_libraries(iw_ffmpeg INTERFACE ${_ff_archives} libfiles-zlib Threads::Threads m)
    else()
        target_link_libraries(iw_ffmpeg INTERFACE "$<LINK_GROUP:RESCAN,${_ff_archives},libfiles-zlib>" Threads::Threads m)
    endif()
    add_library(iw::ffmpeg ALIAS iw_ffmpeg)
    return()
endif()

get_filename_component(_git_cmd_dir "${GIT_EXECUTABLE}" DIRECTORY)
find_program(IW_GIT_BASH bash HINTS "${_git_cmd_dir}/../bin" NO_DEFAULT_PATH REQUIRED)

FetchContent_Declare(iw_msys_make
    URL https://repo.msys2.org/msys/x86_64/make-4.4.1-3-x86_64.pkg.tar.zst
    URL_HASH SHA256=af0bdba17f06fe037f0194069adaa31a8fe45f1a11381501896aea1fae37bd5d
    DOWNLOAD_EXTRACT_TIMESTAMP FALSE
    SOURCE_SUBDIR no-cmake-project)
FetchContent_MakeAvailable(iw_msys_make)

if(MSVC_CXX_ARCHITECTURE_ID STREQUAL "X86")
    set(_arch x86)
else()
    set(_arch x86_64)
endif()
set(_ff_root "${CMAKE_CURRENT_BINARY_DIR}/ffmpeg-${_arch}")
set(_ff_build "${_ff_root}")
set(_ff_zlib_dir "${_ff_root}-zlib")
if(CMAKE_CONFIGURATION_TYPES)
    # Debug and Release cannot share objects or the staged zlib: they use different CRTs.
    string(APPEND _ff_build "/$<CONFIG>")
    string(APPEND _ff_zlib_dir "/$<CONFIG>")
endif()
set(_ff_make "${iw_msys_make_SOURCE_DIR}/usr/bin/make.exe")
get_filename_component(_ff_tools "${CMAKE_C_COMPILER}" DIRECTORY)

# Stage libfiles' static zlib-ng as zlib.lib so FFmpeg's MSVC configure links the same archive.
file(GENERATE OUTPUT "${_ff_zlib_dir}/zlib_includes.txt" CONTENT
    "$<JOIN:$<TARGET_PROPERTY:libfiles-zlib,INTERFACE_INCLUDE_DIRECTORIES>,\n>\n")
add_custom_command(
    OUTPUT "${_ff_zlib_dir}/zlib.lib"
    COMMAND "${CMAKE_COMMAND}" -E make_directory "${_ff_zlib_dir}"
    COMMAND "${CMAKE_COMMAND}" -E copy_if_different "$<TARGET_FILE:libfiles-zlib>" "${_ff_zlib_dir}/zlib.lib"
    DEPENDS libfiles-zlib)
add_custom_target(iw_ffmpeg_zlib DEPENDS "${_ff_zlib_dir}/zlib.lib")

ExternalProject_Add(iw_ffmpeg_build
    SOURCE_DIR "${iw_ffmpeg_source_SOURCE_DIR}"
    BINARY_DIR "${_ff_root}"
    DOWNLOAD_COMMAND "" UPDATE_COMMAND "" PATCH_COMMAND ""
    CONFIGURE_COMMAND "${CMAKE_COMMAND}" -E make_directory "${_ff_build}"
        COMMAND "${CMAKE_COMMAND}" -E chdir "${_ff_build}"
            "${IW_GIT_BASH}" "${_ff_script}" configure "${_ff_tools}" <SOURCE_DIR> "${_arch}"
            "${_ff_zlib_dir}" "$<IF:$<CONFIG:Debug>,MTd,MT>"
    BUILD_COMMAND "${CMAKE_COMMAND}" -E chdir "${_ff_build}"
        "${IW_GIT_BASH}" "${_ff_script}" make "${_ff_tools}" "${_ff_make}"
    INSTALL_COMMAND ""
    BUILD_BYPRODUCTS "${_ff_build}/libavformat/avformat.lib"
                     "${_ff_build}/libavcodec/avcodec.lib"
                     "${_ff_build}/libavutil/avutil.lib"
                     "${_ff_build}/libswresample/swresample.lib"
                     "${_ff_build}/libswscale/swscale.lib"
    EXCLUDE_FROM_ALL TRUE)
add_dependencies(iw_ffmpeg_build iw_ffmpeg_zlib)
ExternalProject_Add_StepDependencies(iw_ffmpeg_build configure "${_ff_script}")

add_library(iw_ffmpeg INTERFACE)
add_dependencies(iw_ffmpeg iw_ffmpeg_build)
target_include_directories(iw_ffmpeg SYSTEM INTERFACE "${_ff_build}" "${iw_ffmpeg_source_SOURCE_DIR}")
target_link_libraries(iw_ffmpeg INTERFACE "${_ff_build}/libavformat/avformat.lib"
    "${_ff_build}/libavcodec/avcodec.lib" "${_ff_build}/libswresample/swresample.lib"
    "${_ff_build}/libswscale/swscale.lib" "${_ff_build}/libavutil/avutil.lib" iw::zlib)
add_library(iw::ffmpeg ALIAS iw_ffmpeg)
