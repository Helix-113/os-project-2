#!/bin/sh

BIN=${BIN:-bin}
ROOT=$(pwd)
COLL="$ROOT/$BIN/collector"
TMP=$(mktemp -d)
trap 'rm -rf "$TMP"' EXIT
fails=0

ok()   { echo "[ ok ] system: $1"; }
bad()  { echo "[FAIL] system: $1"; fails=$((fails + 1)); }
field() {
    grep '^SUMMARY ' "$2" | tr ' ' '\n' | sed -n "s/^$1=//p"
}
sfield() { 
    grep "^SERVER $1 " "$3" | tr ' ' '\n' | sed -n "s/^$2=//p"
}
strays() { pgrep -x loggen | wc -l; }


"$COLL" 1 1 2 20 0 123 0 > "$TMP/o1" 2> "$TMP/e1"; rc=$?
if [ $rc -eq 0 ] && [ "$(field accepted "$TMP/o1")" = 20 ] && [ "$(field processed "$TMP/o1")" = 20 ] \
   && [ "$(field failed "$TMP/o1")" = 0 ] && [ "$(field interrupted "$TMP/o1")" = 0 ] \
   && [ "$(field peak "$TMP/o1")" -le 2 ] && grep -qx READY "$TMP/e1"; then
    ok "1 server, 20 records: accepted=processed=20, peak<=2, READY on stderr"
else bad "1 server, 20 records"; fi


"$COLL" 10 4 1 2000 0 123 0 > "$TMP/o2" 2> /dev/null; rc=$?
good=1
for i in 1 2 3 4 5 6 7 8 9 10; do [ "$(sfield $i total "$TMP/o2")" = 2000 ] || good=0; done
if [ $rc -eq 0 ] && [ $good = 1 ] && [ "$(field processed "$TMP/o2")" = 20000 ] \
   && [ "$(field peak "$TMP/o2")" = 1 ] && [ "$(grep -c '^SERVER ' "$TMP/o2")" = 10 ] \
   && [ "$(grep -c '^SUMMARY ' "$TMP/o2")" = 1 ]; then
    ok "10 servers, 4 workers, capacity 1: 20000 records, peak=1, 10 SERVER lines + 1 SUMMARY"
else bad "10 servers, capacity 1"; fi


"$COLL" 3 2 16 500 0 77 0 > "$TMP/o3" 2> /dev/null; rc=$?
zero=1
for i in 4 5 6 7 8 9 10; do [ "$(sfield $i total "$TMP/o3")" = 0 ] || zero=0; done
if [ $rc -eq 0 ] && [ $zero = 1 ] && [ "$(sfield 3 total "$TMP/o3")" = 500 ]; then
    ok "3 servers: servers 4..10 report zeros"
else bad "inactive servers"; fi


want=0
for i in 1 2 3 4 5 6 7 8 9 10; do
    a=$(sfield $i error_alerts "$TMP/o2"); b=$(sfield $i login_alerts "$TMP/o2"); want=$((want + a + b))
done
got=$(grep -c '^ALERT ' "$TMP/o2")
if [ "$got" = "$want" ] && [ "$want" -gt 0 ]; then ok "ALERT lines ($got) equal recorded alerts ($want)"
else bad "ALERT lines $got vs recorded $want"; fi


"$COLL" 5 3 8 3000 0 99 0 > "$TMP/o5a" 2> /dev/null
"$COLL" 5 1 64 3000 0 99 0 > "$TMP/o5b" 2> /dev/null
if [ "$(grep '^SERVER ' "$TMP/o5a" | cut -d' ' -f1-5)" = "$(grep '^SERVER ' "$TMP/o5b" | cut -d' ' -f1-5)" ]; then
    ok "counts do not depend on workers or capacity"
else bad "counts differ between configurations"; fi


before=$(strays)
start=$(date +%s)
"$COLL" 4 1 2 100000 0 123 20000 > "$TMP/o6" 2> "$TMP/e6" &
pid=$!
sleep 1
kill -TERM $pid
wait $pid; rc=$?
took=$(( $(date +%s) - start ))
acc=$(field accepted "$TMP/o6"); proc=$(field processed "$TMP/o6")
if [ $rc -eq 0 ] && [ "$(field interrupted "$TMP/o6")" = 1 ] && [ "$(field failed "$TMP/o6")" = 0 ] \
   && [ -n "$acc" ] && [ "$acc" = "$proc" ] && [ $took -le 5 ] && [ "$(strays)" = "$before" ]; then
    ok "SIGTERM: exit 0, interrupted=1, accepted=processed=$acc, stopped in ${took}s, no stray children"
else bad "SIGTERM stop (rc=$rc accepted=$acc processed=$proc took=${took}s)"; fi
zombies=$(ps -eo stat,ppid | awk -v p=$pid '$1 ~ /^Z/ && $2 == p' | wc -l)
[ "$zombies" = 0 ] && ok "no zombies after the stop" || bad "zombies left: $zombies"


"$COLL" 3 2 4 100000 0 5 10000 > "$TMP/o7" 2> /dev/null &
pid=$!
sleep 1
kill -INT $pid
wait $pid; rc=$?
if [ $rc -eq 0 ] && [ "$(field interrupted "$TMP/o7")" = 1 ] && [ "$(field accepted "$TMP/o7")" = "$(field processed "$TMP/o7")" ]; then
    ok "SIGINT: same clean stop"
else bad "SIGINT stop (rc=$rc)"; fi


if command -v setsid >/dev/null 2>&1; then
   
    setsid "$COLL" 3 2 4 100000 0 5 10000 > "$TMP/o8" 2>/dev/null &
    gpid=$!
    sleep 1
    /bin/kill -s INT -- "-$gpid"
    for i in 1 2 3 4 5 6 7 8 9 10; do kill -0 "$gpid" 2>/dev/null || break; sleep 0.5; done
    sleep 0.3
    if [ "$(field interrupted "$TMP/o8")" = 1 ] && [ "$(field failed "$TMP/o8")" = 0 ] && [ "$(strays)" = "$before" ]; then
        ok "SIGINT to the whole group: interrupted=1, failed=0, nothing left"
    else
        bad "group SIGINT ($(grep '^SUMMARY' "$TMP/o8"))"
        /bin/kill -s KILL -- "-$gpid" 2>/dev/null
    fi
fi


mkdir "$TMP/empty"
( cd "$TMP/empty" && "$COLL" 3 2 16 100 0 1 0 > "$TMP/o9" 2> "$TMP/e9" ); rc=$?
if [ $rc -ne 0 ] && [ "$(field failed "$TMP/o9")" = 1 ] && [ "$(strays)" = "$before" ]; then
    ok "missing ./bin/loggen: non-zero exit, failed=1, no hang"
else bad "exec failure not reported (rc=$rc)"; fi


"$COLL" 3 1 16 100000 100 7 0 > "$TMP/o10" 2> /dev/null &
pid=$!
sleep 0.7
victim=$(pgrep -P $pid -x loggen | head -n 1)
[ -n "$victim" ] && kill -KILL "$victim"
wait $pid; rc=$?
if [ $rc -ne 0 ] && [ "$(field failed "$TMP/o10")" = 1 ] && [ "$(strays)" = "$before" ]; then
    ok "producer killed with SIGKILL: failed=1, non-zero exit, others cleaned up"
else bad "killed producer (rc=$rc victim=$victim)"; fi


"$COLL" 2 1 16 4000 200 7 0 > "$TMP/o11" 2> /dev/null &
pid=$!
sleep 0.3
audit=$(pgrep -P $pid -x collector | head -n 1)
[ -n "$audit" ] && kill -KILL "$audit"
wait $pid; rc=$?
if [ $rc -ne 0 ] && [ "$(field failed "$TMP/o11")" = 1 ] && [ "$(strays)" = "$before" ]; then
    ok "audit process killed: reported as failed=1"
else bad "audit death (rc=$rc audit=$audit)"; fi


"$COLL" 2 2 4 0 0 1 0 > "$TMP/o12" 2> /dev/null; rc=$?
if [ $rc -eq 0 ] && [ "$(field processed "$TMP/o12")" = 0 ] && [ "$(field failed "$TMP/o12")" = 0 ]; then
    ok "zero records per server: clean empty run"
else bad "zero records"; fi
"$COLL" 11 1 1 1 0 1 0 > /dev/null 2>&1; [ $? -eq 2 ] && ok "argument out of range rejected (exit 2)" || bad "argument check"


"$COLL" 2 1 16 60000 100 3 0 > /dev/null 2>&1 &
pid=$!
sleep 0.5
lp=$(pgrep -P $pid -x loggen | head -n 1)
if [ -n "$lp" ]; then
    n=$(ls /proc/$lp/fd | wc -l)
   
    [ "$n" -le 4 ] && ok "producer holds only $n descriptors (no pipe/listener leaked)" || bad "producer has $n descriptors"
else bad "could not find a producer to inspect"; fi
kill -TERM $pid; wait $pid

echo
if [ $fails -eq 0 ]; then echo "system tests: all passed"; exit 0; fi
echo "system tests: $fails failed"; exit 1
