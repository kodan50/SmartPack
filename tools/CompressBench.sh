#!/usr/bin/env bash

# Compare common command-line compressors on one file or directory. Generated
# archives are scratch files: they are measured and removed after each run.
set -uo pipefail

usage() {
    cat <<'EOF'
Usage: CompressBench.sh --in PATH --out DIR [--compare FILE]

  --in PATH       File or directory to compress
  --out DIR       Directory for the CSV report and temporary archives
  --compare FILE  Include an existing file's size in the ranking
  -h, --help      Show this help

Note: zstd_22_long31 archives need `zstd --long=31 -d` to decompress and use
a lot of memory. The input is tarred first, so all methods see the same bytes.

The report is written to DIR/compression_results.csv. Compressor errors are
recorded as failed rows and do not stop the remaining benchmarks.
EOF
}

INPUT=
OUT_DIR=
COMPARE=
while (($#)); do
    case "$1" in
        --in)      (($# >= 2)) || { echo "Missing value for --in" >&2; exit 2; }; INPUT=$2; shift 2 ;;
        --out)     (($# >= 2)) || { echo "Missing value for --out" >&2; exit 2; }; OUT_DIR=$2; shift 2 ;;
        --compare) (($# >= 2)) || { echo "Missing value for --compare" >&2; exit 2; }; COMPARE=$2; shift 2 ;;
        -h|--help) usage; exit 0 ;;
        *) echo "Unknown argument: $1" >&2; usage >&2; exit 2 ;;
    esac
done

if [[ -z $INPUT || -z $OUT_DIR ]]; then
    usage >&2
    exit 2
fi
if [[ ! -e $INPUT ]]; then echo "Input does not exist: $INPUT" >&2; exit 2; fi
if [[ -n $COMPARE && ! -f $COMPARE ]]; then echo "Compare file does not exist or is not a file: $COMPARE" >&2; exit 2; fi
if ! mkdir -p -- "$OUT_DIR"; then echo "Cannot create output directory: $OUT_DIR" >&2; exit 2; fi

RESULTS_FILE="$OUT_DIR/compression_results.csv"
SCRATCH=$(mktemp -d "$OUT_DIR/.compressbench.XXXXXX") || { echo "Cannot create scratch directory in $OUT_DIR" >&2; exit 2; }
cleanup() { rm -rf -- "$SCRATCH"; }
trap cleanup EXIT

size_bytes() {
    # Apparent size in bytes (sum of file sizes), not disk blocks, so it is
    # comparable with the compressed byte counts. Falls back to du -sk
    # (block-rounded) only where find -printf is unavailable.
    if [[ -f $1 ]]; then
        wc -c < "$1" | tr -d '[:space:]'
    elif find "$1" -type f -printf '' 2>/dev/null; then
        find "$1" -type f -printf '%s\n' | awk '{ s += $1 } END { printf "%d", s }'
    else
        du -sk -- "$1" | awk '{print $1 * 1024}'
    fi
}

ORIGINAL_BYTES=$(size_bytes "$INPUT") || { echo "Could not measure input" >&2; exit 2; }
[[ $ORIGINAL_BYTES =~ ^[0-9]+$ ]] || { echo "Invalid input size: $ORIGINAL_BYTES" >&2; exit 2; }
if (( ORIGINAL_BYTES == 0 )); then echo "Input contains zero bytes; ratios cannot be calculated" >&2; exit 2; fi

csv_quote() { local s=${1//\"/\"\"}; printf '"%s"' "$s"; }
printf 'Method,Status,CompressedBytes,PercentOfInput,Seconds,Error\n' > "$RESULTS_FILE" || { echo "Cannot write report: $RESULTS_FILE" >&2; exit 2; }

record() {
    local method=$1 status=$2 bytes=$3 percent=$4 seconds=$5 error=$6
    { csv_quote "$method"; printf ',%s,%s,%s,%s,' "$status" "$bytes" "$percent" "$seconds"; csv_quote "$error"; printf '\n'; } >> "$RESULTS_FILE" || { echo "Failed writing report" >&2; exit 2; }
}

# Archive directory contents consistently, without embedding the source's
# absolute parent path. For a file, feed its basename from its parent.
make_tar() {
    local input=$1 dest=$2
    tar -cf "$dest" -C "$(dirname -- "$input")" -- "$(basename -- "$input")"
}

run_archive() {
    local name=$1 ext=$2; shift 2
    local archive="$SCRATCH/result.$ext" start end seconds bytes percent status error
    rm -f -- "$archive"
    printf 'Running %-22s' "$name"
    start=$(date +%s.%N) || { echo "Clock read failed" >&2; return 2; }
    error=
    "$@" "$archive" 2>"$SCRATCH/stderr"
    status=$?
    end=$(date +%s.%N) || { echo "Clock read failed" >&2; return 2; }
    seconds=$(awk -v s="$start" -v e="$end" 'BEGIN { printf "%.3f", e-s }')
    if (( status == 0 )) && [[ -f $archive ]]; then
        bytes=$(wc -c < "$archive" | tr -d '[:space:]')
        [[ $bytes =~ ^[0-9]+$ ]] || { echo "Could not measure output of $name" >&2; return 2; }
        percent=$(awk -v a="$bytes" -v b="$ORIGINAL_BYTES" 'BEGIN { printf "%.4f", 100*a/b }')
        record "$name" PASS "$bytes" "$percent" "$seconds" ""
        printf ' %s bytes (%s%%)\n' "$bytes" "$percent"
    else
        error=$(tr '\n' ' ' < "$SCRATCH/stderr" | sed 's/[[:space:]]\+/ /g; s/^ //; s/ $//')
        [[ -n $error ]] || error="compressor exited with status $status or produced no output"
        record "$name" FAIL "" "" "$seconds" "$error"
        printf ' FAILED (exit %s)\n' "$status"
        printf '  %s\n' "$error" >&2
    fi
    rm -f -- "$archive" "$SCRATCH/stderr" || { echo "Could not remove scratch output" >&2; return 2; }
}

# 7z also reads the tar so every method compresses the same byte stream.
compress_7z() { make_tar "$INPUT" "$SCRATCH/input.tar" && 7z a -bd -y -t7z -m0=lzma2 -mx=9 "$1" "$SCRATCH/input.tar" >/dev/null; local rc=$?; rm -f -- "$SCRATCH/input.tar"; return "$rc"; }
compress_xz() { make_tar "$INPUT" "$SCRATCH/input.tar" && xz -9e -c "$SCRATCH/input.tar" > "$1"; local rc=$?; rm -f -- "$SCRATCH/input.tar"; return "$rc"; }
compress_zstd() { make_tar "$INPUT" "$SCRATCH/input.tar" && zstd -q -19 -c "$SCRATCH/input.tar" > "$1"; local rc=$?; rm -f -- "$SCRATCH/input.tar"; return "$rc"; }
compress_zstd_long() { make_tar "$INPUT" "$SCRATCH/input.tar" && zstd -q -22 --long=31 -c "$SCRATCH/input.tar" > "$1"; local rc=$?; rm -f -- "$SCRATCH/input.tar"; return "$rc"; }
compress_gzip() { make_tar "$INPUT" "$SCRATCH/input.tar" && gzip -9 -c "$SCRATCH/input.tar" > "$1"; local rc=$?; rm -f -- "$SCRATCH/input.tar"; return "$rc"; }
compress_bzip2() { make_tar "$INPUT" "$SCRATCH/input.tar" && bzip2 -9 -c "$SCRATCH/input.tar" > "$1"; local rc=$?; rm -f -- "$SCRATCH/input.tar"; return "$rc"; }

run_archive 7z_lzma2_9 7z compress_7z || exit 2
run_archive xz_9e xz compress_xz || exit 2
run_archive zstd_19 zst compress_zstd || exit 2
run_archive zstd_22_long31 zst compress_zstd_long || exit 2
run_archive gzip_9 gz compress_gzip || exit 2
run_archive bzip2_9 bz2 compress_bzip2 || exit 2

if [[ -n $COMPARE ]]; then
    COMPARE_BYTES=$(wc -c < "$COMPARE" | tr -d '[:space:]') || { echo "Could not measure compare file" >&2; exit 2; }
    [[ $COMPARE_BYTES =~ ^[0-9]+$ ]] || { echo "Invalid compare file size" >&2; exit 2; }
    COMPARE_PERCENT=$(awk -v a="$COMPARE_BYTES" -v b="$ORIGINAL_BYTES" 'BEGIN { printf "%.4f", 100*a/b }')
    # Commas would misalign the displayed table, so strip them from the label.
    COMPARE_LABEL="compare: $(basename -- "$COMPARE")"
    record "${COMPARE_LABEL//,/_}" BASELINE "$COMPARE_BYTES" "$COMPARE_PERCENT" "" ""
fi

echo
echo "Results (smallest successful output first):"
if command -v column >/dev/null 2>&1; then
    { head -n 1 "$RESULTS_FILE"; tail -n +2 "$RESULTS_FILE" | awk -F, '$2 == "PASS" || $2 == "BASELINE"' | sort -t, -k3,3n; tail -n +2 "$RESULTS_FILE" | awk -F, '$2 == "FAIL"'; } | column -s, -t
else
    cat "$RESULTS_FILE"
fi
echo "CSV saved to: $RESULTS_FILE"
