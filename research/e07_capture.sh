#!/system/bin/sh
# Capture dji_sys outgoing sendto for N seconds.
# strace -xx renders every byte as \xNN so full payloads are kept.
# -f follows all dji_sys threads; -s 128 keeps whole 37/35-byte frames.
# No process is stopped, no frame is injected: the real controller drives it.
DUR=${1:-30}
OUT=${2:-/data/local/tmp/e07cap.txt}
SYS=$(pidof dji_sys)
if [ -z "$SYS" ]; then echo "no dji_sys"; exit 1; fi
rm -f "$OUT"
strace -f -tt -xx -s 128 -e trace=sendto -p "$SYS" -o "$OUT" &
STP=$!
sleep "$DUR"
kill "$STP" 2>/dev/null
sleep 1
echo "done pid=$SYS lines=$(wc -l < "$OUT")"
