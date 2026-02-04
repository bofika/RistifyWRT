#!/bin/sh
set -eu

INGEST_TYPE=${1:-}
INGEST_URL=${2:-}
PAT_MS=${3:-100}
PMT_MS=${4:-100}
LOGLEVEL=${5:-info}

if [ -z "$INGEST_TYPE" ] || [ -z "$INGEST_URL" ]; then
    echo "Usage: ingest_ffmpeg.sh <rtmp|srt> <url> [pat_ms] [pmt_ms] [loglevel]" >&2
    exit 1
fi

FFMPEG_BIN=${FFMPEG_BIN:-/usr/bin/ffmpeg}

case "$LOGLEVEL" in
    error) FFLOG=error ;;
    warn) FFLOG=warning ;;
    info) FFLOG=info ;;
    debug) FFLOG=debug ;;
    *) FFLOG=info ;;
 esac

PAT_SEC=$(awk -v ms="$PAT_MS" 'BEGIN { printf "%.3f", ms/1000.0 }')
PMT_SEC=$(awk -v ms="$PMT_MS" 'BEGIN { printf "%.3f", ms/1000.0 }')

INPUT_ARGS=""
case "$INGEST_TYPE" in
    rtmp)
        INPUT_ARGS="-listen 1 -f flv -i $INGEST_URL"
        ;;
    srt)
        INPUT_ARGS="-i $INGEST_URL"
        ;;
    *)
        echo "Unknown ingest type: $INGEST_TYPE" >&2
        exit 1
        ;;
 esac

# MPEG-TS mux with frequent PAT/PMT and H.264 Annex-B when needed
# NOTE: -bsf:v h264_mp4toannexb is safe for MP4/FLV inputs and ensures Annex-B for TS
exec "$FFMPEG_BIN" \
    -hide_banner -loglevel "$FFLOG" \
    -analyzeduration 2M -probesize 2M \
    -hwaccel none \
    $INPUT_ARGS \
    -c copy -bsf:v h264_mp4toannexb \
    -f mpegts \
    -mpegts_flags +pat_pmt_at_frames+resend_headers \
    -muxdelay 0 -muxpreload 0 \
    -
