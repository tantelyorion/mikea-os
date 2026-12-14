#!/usr/bin/env bash
#
# Reconstruit media/ffmpeg.mod (FFmpeg natif de MikeaOS).
# Necessaire UNIQUEMENT pour modifier le module : un binaire pre-compile est fourni.
# Hote Linux x86_64 ou WSL2 : sudo apt install build-essential musl-tools curl
#
set -euo pipefail

ROOT="$(cd "$(dirname "$0")/.." && pwd)"
WORK="${FFMPEG_WORK:-$ROOT/build-ffmpeg}"

FFMPEG_VER=7.1.1
FFMPEG_SHA=f117507dc501f2a6c11f9241d8d0c3213846cfad91764361af37befd6b6c523d
ZLIB_VER=1.3.1
ZLIB_SHA=17e88863f3600672ab49182f217281b6fc4d3c762bde361935e436a95214d05c

CFLAGS_MOD="-O2 -mno-red-zone -fno-pie -fno-stack-protector -fcf-protection=none -ffunction-sections -fdata-sections"

command -v musl-gcc >/dev/null || { echo "musl-gcc manquant (sudo apt install musl-tools)"; exit 1; }

mkdir -p "$WORK" && cd "$WORK"

fetch() { # url fichier sha256
    [ -f "$2" ] || curl -fL "$1" -o "$2"
    echo "$3  $2" | sha256sum -c -
}
fetch "https://codeload.github.com/FFmpeg/FFmpeg/tar.gz/refs/tags/n$FFMPEG_VER" ffmpeg.tgz "$FFMPEG_SHA"
fetch "https://codeload.github.com/madler/zlib/tar.gz/refs/tags/v$ZLIB_VER" zlib.tgz "$ZLIB_SHA"

if [ ! -f zlib-$ZLIB_VER/libz.a ]; then
    tar xzf zlib.tgz
    (cd zlib-$ZLIB_VER && CC=musl-gcc CFLAGS="$CFLAGS_MOD" ./configure --static >/dev/null && make -s libz.a)
fi

[ -d FFmpeg-n$FFMPEG_VER ] || tar xzf ffmpeg.tgz
cd FFmpeg-n$FFMPEG_VER

if [ ! -f libavformat/libavformat.a ]; then
    ./configure --cc=musl-gcc --ld=musl-gcc \
        --disable-everything --disable-autodetect --disable-programs --disable-doc \
        --disable-network --disable-pthreads --disable-asm --disable-debug \
        --disable-avdevice --disable-avfilter --disable-postproc \
        --enable-zlib \
        --enable-demuxer=wav,mp3,flac,ogg,aac,avi,mov,matroska,gif,mpegps,mpegvideo,image_bmp_pipe,image_jpeg_pipe,image_png_pipe \
        --enable-decoder=pcm_u8,pcm_s16le,pcm_s16be,pcm_s24le,pcm_s32le,pcm_f32le,pcm_alaw,pcm_mulaw,adpcm_ms,adpcm_ima_wav,mp2,mp3,flac,vorbis,aac,mjpeg,png,bmp,gif,mpeg1video,mpeg2video,mpeg4,h264 \
        --enable-parser=mpegaudio,flac,vorbis,aac,mjpeg,png,bmp,gif,mpegvideo,mpeg4video,h264 \
        --extra-cflags="$CFLAGS_MOD -I$WORK/zlib-$ZLIB_VER" \
        --extra-ldflags="-no-pie -static -L$WORK/zlib-$ZLIB_VER" >/dev/null
fi
make -s -j"$(nproc)"
# FFmpeg 7.1 : h2645_sei.o (H.264) en a besoin mais ne le declare pas.
make -s libavcodec/aom_film_grain.o

# --- edition de liens du module -------------------------------------------
FF="$WORK/FFmpeg-n$FFMPEG_VER"
MOD="$ROOT/media/module"
for f in module shim; do
    musl-gcc $CFLAGS_MOD -Wall -I"$FF" -I"$ROOT" -c "$MOD/$f.c" -o "$WORK/$f.o"
done

# La libc de musl (et surtout PAS celle de glibc, que gcc trouverait en premier).
MUSL_LIBC="${MUSL_LIBC:-/usr/lib/x86_64-linux-musl/libc.a}"
[ -f "$MUSL_LIBC" ] || { echo "libc.a de musl introuvable (definir MUSL_LIBC=...)"; exit 1; }

ld -static -nostdlib --gc-sections -T "$MOD/module.ld" -z max-page-size=0x1000 \
    "$WORK/module.o" "$WORK/shim.o" "$FF/libavcodec/aom_film_grain.o" \
    --start-group \
    "$FF/libavformat/libavformat.a" "$FF/libavcodec/libavcodec.a" \
    "$FF/libswscale/libswscale.a" "$FF/libswresample/libswresample.a" \
    "$FF/libavutil/libavutil.a" "$WORK/zlib-$ZLIB_VER/libz.a" \
    "$MUSL_LIBC" "$(gcc -print-libgcc-file-name)" \
    --end-group \
    -o "$WORK/ffmpeg.elf"

# Aucun appel systeme ne doit subsister : il n'y a pas de Linux sous ce code.
if objdump -d "$WORK/ffmpeg.elf" | grep -E $'\t(syscall|sysenter|int +\\$0x80)' >/dev/null; then
    echo "ERREUR : appels systeme restants dans :"
    objdump -d "$WORK/ffmpeg.elf" | awk '/^[0-9a-f]+ <.*>:$/{f=$2} /\tsyscall/{print f}' | sort -u
    exit 1
fi

# Le module (BSS compris) doit tenir sous la pile dediee (media_api.h).
BSS_END=$(nm "$WORK/ffmpeg.elf" | awk '$3=="__bss_end"{print $1}')
[ $((16#$BSS_END)) -le $((0x06000000)) ] || { echo "ERREUR : module trop gros (fin a 0x$BSS_END)"; exit 1; }

objcopy -O binary "$WORK/ffmpeg.elf" "$ROOT/media/ffmpeg.mod"
echo "OK : media/ffmpeg.mod ($(stat -c %s "$ROOT/media/ffmpeg.mod") octets)"
