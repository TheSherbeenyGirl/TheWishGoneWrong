#!/bin/sh
# Converts audio the game cannot decode directly (M4A / AAC / MP3 / FLAC) into
# Ogg Vorbis next to the original: "final treat.m4a" -> "final treat.ogg".
# The originals are never modified or deleted. A file is only (re)converted
# when its .ogg is missing or older than the source, so this is cheap to run
# on every build (CMake target `convert_audio` does exactly that).
#
# Needs ffmpeg with libvorbis (build-time only; the game itself decodes Ogg
# with the bundled stb_vorbis and needs no ffmpeg).
#
# Usage: tools/convert_audio.sh [assets/audio]
set -u
DIR="${1:-$(dirname "$0")/../assets/audio}"
if ! command -v ffmpeg >/dev/null 2>&1; then
    echo "[convert_audio] ffmpeg not found: M4A/MP3/FLAC files in $DIR stay unconverted (install ffmpeg)" >&2
    exit 0
fi
status=0
for src in "$DIR"/*.m4a "$DIR"/*.M4A "$DIR"/*.mp3 "$DIR"/*.MP3 "$DIR"/*.flac "$DIR"/*.FLAC "$DIR"/*.aac "$DIR"/*.AAC; do
    [ -f "$src" ] || continue
    dst="${src%.*}.ogg"
    if [ -f "$dst" ] && [ ! "$src" -nt "$dst" ]; then continue; fi
    echo "[convert_audio] $(basename "$src") -> $(basename "$dst")"
    # -map 0:a:0 drops embedded cover art; 44.1 kHz stereo matches the mixer.
    if ! ffmpeg -nostdin -loglevel error -y -i "$src" -map 0:a:0 -ar 44100 -ac 2 -c:a libvorbis -q:a 6 "$dst.tmp.ogg"; then
        echo "[convert_audio] FAILED: $src" >&2
        rm -f "$dst.tmp.ogg"
        status=1
        continue
    fi
    mv -f "$dst.tmp.ogg" "$dst"
done
exit $status
