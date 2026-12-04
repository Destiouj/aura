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

echo "Running host_test (MP4 Opus)..."
"$OUT/host_test" "$OUT/packets.bin" "$OUT/decoded.pcm"
ls -lh "$OUT/decoded.pcm"

echo "Building mp4ref DASH + WebM host test..."
ROOT=$(cd "$HERE/.." && pwd)
gcc -O2 -std=c99 -DAU_HEAP_ZONE_INHERIT -I"$ROOT/src" -Wall -Wextra -Wno-unused-parameter -Werror \
    "$ROOT/src/media/mp4ref.c" "$HERE/test/test_mp4ref.c" -o "$OUT/test_mp4ref"

echo "Generating 10-second fragmented DASH M4A and 2-second WebM Opus clips..."
ffmpeg -y -v error -f lavfi -i "sine=frequency=440:sample_rate=44100:duration=10" -ac 2 -c:a aac -b:a 192k \
    -movflags frag_keyframe+empty_moov+default_base_moof -frag_duration 1500000 "$OUT/test_dash.m4a"
ffmpeg -y -v error -f lavfi -i "sine=frequency=440:sample_rate=48000:duration=2" -ac 2 -c:a libopus -b:a 48k \
    -f webm "$OUT/test_audio.webm"

echo "Running test_mp4ref..."
"$OUT/test_mp4ref" "$OUT/test_dash.m4a" "$OUT/test_audio.webm" "$OUT/webm_packets.bin" \
    "$OUT/test_dash_self.mov" "$OUT/test_webm_self.mov"

echo "Verifying self-contained DASH .mov decodes cleanly via ffmpeg..."
ffmpeg -v error -i "$OUT/test_dash_self.mov" -f null -

echo "Verifying self-contained WebM Opus .mov extracts and decodes via Opus Decoder sdec..."
python3 "$HERE/test/extract_mp4_opus.py" "$OUT/test_webm_self.mov" "$OUT/webm_self_packets.bin"
"$OUT/host_test" "$OUT/webm_self_packets.bin" "$OUT/webm_self_decoded.pcm"
ls -lh "$OUT/test_dash_self.mov" "$OUT/test_webm_self.mov" "$OUT/webm_self_decoded.pcm"
