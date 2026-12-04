#!/bin/sh
# Compile & run Opus Decoder host test on Linux (gcc + ffmpeg) to verify
# fixed-point libopus + QuickTime 6 ExtendedSoundComponentData framing + dOps.
set -eu

HERE=$(cd "$(dirname "$0")/.." && pwd)
OPUS="$HERE/third_party/opus"
OUT="$HERE/build/host-test"
mkdir -p "$OUT"

CFLAGS="-O2 -std=gnu99 -DHAVE_CONFIG_H -DOPUS_SDEC_HOST_TEST=1 -I$HERE/cfg -I$OPUS/include -I$OPUS/celt -I$OPUS/silk -I$OPUS/silk/fixed -I$OPUS/src -I$HERE/src -Wall -Wextra -Wno-unused-parameter -Wno-sign-compare -Wno-unused-function"

SRCS=""
for d in "$OPUS/celt" "$OPUS/silk" "$OPUS/src"; do
    for f in "$d"/*.c; do
        [ -f "$f" ] || continue
        SRCS="$SRCS $f"
    done
done

echo "Building host_test..."
gcc $CFLAGS $SRCS "$HERE/src/opus_libc.c" "$HERE/src/opus_sdec.c" "$HERE/test/host_test.c" -lm -o "$OUT/host_test"

echo "Generating 2-second stereo 440 Hz Opus MP4 test clip..."
ffmpeg -y -v error -f lavfi -i "sine=frequency=440:sample_rate=48000:duration=2" -ac 2 -c:a libopus -b:a 48k "$OUT/test_opus.mp4"
python3 "$HERE/test/extract_mp4_opus.py" "$OUT/test_opus.mp4" "$OUT/packets.bin"

echo "Running host_test..."
"$OUT/host_test" "$OUT/packets.bin" "$OUT/decoded.pcm"
ls -lh "$OUT/decoded.pcm"
