#!/bin/sh
# Build Opus Decoder 1.0 (QuickTime 6 'sdec' PowerPC component for Mac OS 9)
# using Retro68 GCC + MakePEF + tools/pack_opus_component.py.
set -eu

HERE=$(cd "$(dirname "$0")" && pwd)
ROOT=$(cd "$HERE/.." && pwd)
. "$ROOT/toolchain/find.sh"

CC="$RETRO68/bin/powerpc-apple-macos-gcc"
MAKEPEF="$RETRO68/bin/MakePEF"
OUT="$HERE/build/ppc"
OBJ="$OUT/obj"
mkdir -p "$OBJ"

OPUS="$HERE/third_party/opus"
CFLAGS="-O2 -mcpu=750 -fno-stack-protector -std=gnu99 -DHAVE_CONFIG_H -I$HERE/cfg -I$OPUS/include -I$OPUS/celt -I$OPUS/silk -I$OPUS/silk/fixed -I$OPUS/src -I$HERE/src -Wall -Wextra -Wno-unused-parameter -Wno-sign-compare -Wno-unused-function -ffunction-sections -fdata-sections"

echo "Compiling libopus 1.5.2 fixed-point decoder..."
OPUS_SRCS=""
for d in "$OPUS/celt" "$OPUS/silk" "$OPUS/src"; do
    for f in "$d"/*.c; do
        [ -f "$f" ] || continue
        base=$(basename "$f" .c)
        dirtag=$(basename "$d")
        objf="$OBJ/${dirtag}_${base}.o"
        "$CC" $CFLAGS -c "$f" -o "$objf"
        OPUS_SRCS="$OPUS_SRCS $objf"
    done
done

echo "Compiling opus_libc.c & opus_sdec.c..."
"$CC" -O2 -mcpu=750 -fno-stack-protector -std=gnu99 -fno-builtin -fno-tree-loop-distribute-patterns -Wall -Wextra -c "$HERE/src/opus_libc.c" -o "$OBJ/opus_libc.o"
"$CC" -O2 -mcpu=750 -fno-stack-protector -std=gnu99 -DHAVE_CONFIG_H -I"$HERE/cfg" -I"$OPUS/include" -I"$HERE/src" -Wall -Wextra -Wno-unused-parameter -c "$HERE/src/opus_sdec.c" -o "$OBJ/opus_sdec.o"

echo "Linking XCOFF shared object..."
"$CC" -shared -nostdlib -Wl,-bE:"$HERE/src/opus_sdec.exp" \
    -L"$RETRO68/powerpc-apple-macos/lib" \
    "$OBJ/opus_sdec.o" "$OBJ/opus_libc.o" $OPUS_SRCS \
    -lInterfaceLib -lgcc \
    -o "$OUT/OpusDecoder.so"

echo "Converting to PEF..."
"$MAKEPEF" "$OUT/OpusDecoder.so" -o "$OUT/OpusDecoder.pef"

echo "Packing QuickTime 6 'sdec' component..."
DATE=${SOURCE_DATE_EPOCH:-$(git -C "$ROOT" log -1 --format=%ct 2>/dev/null || date +%s)}
SOURCE_DATE_EPOCH="$DATE" python3 "$HERE/tools/pack_opus_component.py" \
    "$OUT/OpusDecoder.pef" "$OUT/Opus_Decoder_1.0" "Opus Decoder 1.0"
ls -lh "$OUT/OpusDecoder.pef" "$OUT/Opus_Decoder_1.0.bin" "$OUT/Opus_Decoder_1.0.hqx"
