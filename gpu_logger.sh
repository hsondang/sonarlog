#!/usr/bin/env bash
# gpu_logger.sh — simple nvidia-smi CSV logger
# Usage:
#   gpu_logger.sh [-i <ms>] <output_file.csv>
#     -i <ms>   Sampling interval in milliseconds (default: 1000)

set -euo pipefail

# Defaults
INTERVAL_MS=1000

print_usage() {
  echo "Usage: $0 [-i <ms>] <output_file.csv>"
  echo "  -i <ms>   Sampling interval in milliseconds (default: 1000)"
}

# Parse options
while getopts ":i:h" opt; do
  case "$opt" in
    i) INTERVAL_MS="${OPTARG}" ;;
    h) print_usage; exit 0 ;;
    \?) echo "Error: Invalid option -$OPTARG" >&2; print_usage; exit 2 ;;
    :)  echo "Error: Option -$OPTARG requires an argument." >&2; print_usage; exit 2 ;;
  esac
done
shift $((OPTIND -1))

# Required positional: output file
if [[ $# -lt 1 ]]; then
  echo "Error: output file is required." >&2
  print_usage
  exit 2
fi
OUT_FILE="$1"

# Basic validation
if ! command -v nvidia-smi >/dev/null 2>&1; then
  echo "Error: nvidia-smi not found in PATH." >&2
  exit 127
fi
if [[ "$INTERVAL_MS" =~ ^[0-9]+$ ]] && (( INTERVAL_MS >= 1 )); then
  : # ok
else
  echo "Error: -i must be a positive integer (milliseconds)." >&2
  exit 2
fi

# Ensure output directory exists
mkdir -p "$(dirname "$OUT_FILE")"

# Fixed metric set; CSV without units
QUERY="timestamp,index,utilization.gpu,utilization.memory,memory.used,memory.total,temperature.gpu,clocks.sm,clocks.mem,power.draw"

echo "Logging GPU metrics every ${INTERVAL_MS} ms to: $OUT_FILE"
echo "Press Ctrl-C to stop."

# Replace this shell with nvidia-smi so Ctrl-C works naturally
exec nvidia-smi \
  --query-gpu="$QUERY" \
  --format=csv,nounits \
  -lms "$INTERVAL_MS" > "$OUT_FILE"