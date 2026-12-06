#!/bin/sh
set -eu
# Windows, from Git for Windows' Bash with MSVC:
#   configure-ffmpeg.sh configure <compiler folder> <source> <arch> <zlib folder> <MT|MTd>
#   configure-ffmpeg.sh make <compiler folder> <make>
# Linux, with the C compiler CMake uses:
#   configure-ffmpeg.sh linux <source> <compiler>
if [ "$1" = linux ]; then
    source_dir=$2
    set -- --cc="$3" --enable-pic
else
    PATH="$(cygpath -u "$2"):$PATH"
    export PATH
    if [ "$1" = make ]; then
        "$(cygpath -u "$3")" -j6
        test -s libavformat/avformat.lib && test -s libavcodec/avcodec.lib && test -s libavutil/avutil.lib &&
            test -s libswresample/swresample.lib && test -s libswscale/swscale.lib
        exit
    fi
    source_dir=$(cygpath -u "$3")
    case "$6" in
        MT) crt=libcmt.lib ;;
        MTd) crt=libcmtd.lib ;;
        *) printf 'Unsupported MSVC runtime: %s\n' "$6" >&2; exit 2 ;;
    esac
    zlib_cflags=""
    zlib_ldflags=""
    if [ "${5:-}" != "" ]; then
        zlib_dir=$(cygpath -u "$5")
        if [ -f "$zlib_dir/zlib_includes.txt" ]; then
            while IFS= read -r inc; do
                inc=$(printf '%s' "$inc" | tr -d '\r')
                [ -n "$inc" ] && zlib_cflags="$zlib_cflags -I$(cygpath -u "$inc")"
            done < "$zlib_dir/zlib_includes.txt"
        fi
        zlib_ldflags="-LIBPATH:$(cygpath -w "$5")"
    fi
    set -- --toolchain=msvc --arch="$4" --extra-cflags="-$6 -Zl $zlib_cflags" --extra-ldflags="$crt $zlib_ldflags"
fi

# Local playback and packet-copy editing. ImageWalker owns all input and
# output; do not enable network or file protocols, encoders, or programs.
exec "$source_dir/configure" "$@" \
    --disable-x86asm --disable-asm \
    --disable-all --disable-autodetect --disable-network --enable-zlib --enable-avformat --enable-avcodec --enable-avutil \
    --enable-swscale --enable-swresample \
    --enable-static --disable-shared --disable-doc --disable-programs --disable-debug \
    --enable-demuxer=aac,aiff,asf,avi,flac,flv,matroska,mov,mp3,mpegps,mpegts,ogg,wav \
    --enable-muxer=adts,aiff,asf,avi,flac,flv,ipod,matroska,mov,mp3,mp4,mpegts,ogg,opus,tg2,tgp,wav,webm \
    --enable-parser=aac,aac_latm,ac3,dca,av1,flac,h264,hevc,mpegaudio,mpeg4video,mpegvideo,opus,vorbis,vc1,vp8,vp9 \
    --enable-decoder=h264,hevc,mpeg1video,mpeg2video,mpeg4,h263,h263i,msmpeg4v2,msmpeg4v3,vc1,wmv1,wmv2,wmv3 \
    --enable-decoder=vp8,vp9,rawvideo,mjpeg,flv,ffv1,theora,dvvideo,prores \
    --enable-decoder=aac,aac_latm,ac3,eac3,alac,dca,flac,mp2,mp3,opus,vorbis,wmav1,wmav2,wmapro,wmalossless \
    --enable-decoder=pcm_*,adpcm_ms,adpcm_ima_wav
