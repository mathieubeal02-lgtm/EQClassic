#!/bin/bash
# The living world for good (README.md): world.py with what it needs around it, started with the machine,
# stopped on demand, its logs kept small.
# Usage: population.sh install <folder>   builds eqbot and copies it here with the scripts; then, there:
#        population.sh start|stop|status
# start:  waits for the servers; the first time, places the bots in the ladder's first zone and binds them
#         there; then world.py (again if it dies), chatd (chat) and watchdog.py (crashes and hangs of the zones).
# stop:   the bots log out, everything ends: two minutes at most. To do before the servers are restarted.
# Settings: world.ini and bots.ini next to this script (made from the examples at install).
# Logs: logs/world/ ; those of the bots are cut to their last 2 MB when they pass 8. The servers' own logs
# (EQC_SERVER_LOGS, default ~/eqc-server/logs: 13 MB an hour with 13 bots) too: past 20 MB, the last 2 go to .old.
cd "$(dirname "$(realpath "$0")")"
LOGS=$PWD/logs/world
PIDFILE=$LOGS/population.pid
INI=$PWD/world.ini
DB="mysql --skip-ssl -u${EQC_DB_USER:-eqc} -p${EQC_DB_PASS:-eqc} ${EQC_DB_NAME:-eqclassic}"
export EQBOT_MAPS=${EQBOT_MAPS:-$HOME/eqc-server/Maps/Maps}
export EQBOT_ZONELINES=$PWD/paths/zonelines.tsv
export BOTD_LOGS=$LOGS
SERVER_LOGS=${EQC_SERVER_LOGS:-$HOME/eqc-server/logs}

running() { [ -s "$PIDFILE" ] && tr '\0' ' ' 2>/dev/null < "/proc/$(cat "$PIDFILE")/cmdline" | grep -q 'population[.]sh run'; }
ini() { sed -n "s/^$1 *= *//p" "$INI" | head -1; }
TZ_=$([ -s "$INI" ] && ini timezone); [ -n "$TZ_" ] && export TZ=$TZ_	# the hours of the curve (a server is often on UTC)
eqbot() { realpath "$(ini eqbot)"; }
bots() { local e; e=$(eqbot); for p in $(pgrep -x eqbot); do [ "$(readlink "/proc/$p/exe")" = "$e" ] && echo "$p"; done; }	# ours only

install_to() {
  local to=$1
  mkdir -p "$to" && to=$(realpath "$to") || return 1
  [ -s "$to/logs/world/population.pid" ] && "$to/population.sh" status | grep -q '^running' && { echo "stop it first: $to/population.sh stop"; return 1; }
  ../eqbot/build.sh "$to/eqbot.new" > /dev/null && mv "$to/eqbot.new" "$to/eqbot" || return 1
  for f in *.py *.sh *.txt *.example chat paths; do rm -rf "${to:?}/$f"; cp -rp "$f" "$to/"; done
  [ -e "$to/bots.ini" ] || cp bots.ini.example "$to/bots.ini"
  [ -e "$to/world.ini" ] || sed 's#^eqbot *=.*#eqbot = ./eqbot#' world.ini.example > "$to/world.ini"
  echo "installed in $to: $to/population.sh start"
}

place() {	# once for each people: its bots exist, stand in the first zone of their ladder, are bound there and have food
  local name first count classes zone of
  python3 world.py "$INI" --peoples > "$LOGS/peoples.txt" || return 1
  while read -r name first count classes zone <&3; do
    of=; [ "$name" = world ] || of=.$name	# placed, start.txt and setup.txt of the first people; placed.qeynos...
    [ -e "$LOGS/placed$of" ] && continue
    $DB -N -e "SELECT safe_x, safe_y, safe_z FROM zone WHERE short_name = '$zone'" > "$LOGS/start$of.txt"
    [ -s "$LOGS/start$of.txt" ] || { echo "$(date '+%F %T') no safe point for $zone"; return 1; }
    [ "$classes" = - ] && classes=
    EQBOT=$(eqbot) BOTD_BIND=1 BOTD_FIRST=$first BOTD_CLASSES=$classes ./setup-accounts.sh "$count" "$zone" "$LOGS/start$of.txt" > "$LOGS/setup$of.txt" 2>&1 \
      && date > "$LOGS/placed$of" || return 1
  done 3< "$LOGS/peoples.txt"
}

trim() {
  for f in "$LOGS"/*.log "$LOGS"/*.out logs/*.log; do
    [ "$(stat -c %s "$f" 2>/dev/null || echo 0)" -gt 8000000 ] || continue
    tail -c 2000000 "$f" > "$f.old"
    awk '/action=EnterZone/{s=$0} /action=Zoned from/{s=s"\n"$0} END{if(s)print s}' "$f.old" > "$LOGS/last"	# where the bot is: world.py reads it at its start
    cat "$LOGS/last" > "$f"	# (the writers append)
  done
  for f in "$SERVER_LOGS"/eqc_*.log; do	# (not zone0.log and the like: opened by the shell, they are not in append mode)
    [ "$(stat -c %s "$f" 2>/dev/null || echo 0)" -gt 20000000 ] || continue
    tail -c 2000000 "$f" > "$f.old" && : > "$f"
  done
}

run() {
  local world= chat= dog= stopping= minutes=0
  trap 'stopping=1; [ -n "$world" ] && kill -USR1 "$world" 2>/dev/null' TERM INT
  echo "$(date '+%F %T') up, pid $$"
  until ss -lnu | grep -q ':5999 ' && ss -lnt | grep -q ':9000 '; do
    [ -n "$stopping" ] && return
    sleep 5
  done
  sleep 10
  for p in $(bots); do kill "$p"; done	# left by a run that was killed
  $DB -e "DELETE FROM active_accounts WHERE lsaccount IN (SELECT id FROM login_accounts WHERE name LIKE 'bot\\_%')"
  place || { echo "$(date '+%F %T') could not place the bots: see $LOGS/setup.txt"; return 1; }
  if ! curl -s "127.0.0.1:${CHATD_PORT:-7780}/health" > /dev/null; then
    python3 chatd.py bots.ini >> "$LOGS/chatd.out" 2>&1 & chat=$!
  fi
  python3 watchdog.py --restart "$LOGS/watchdog.log" > /dev/null 2>&1 & dog=$!
  while [ -z "$stopping" ]; do
    python3 world.py "$INI" >> "$LOGS/world.out" 2>&1 & world=$!
    echo "$(date '+%F %T') world.py, pid $world"
    while kill -0 "$world" 2>/dev/null; do
      sleep 5 & wait $! 2>/dev/null	# (a signal ends the wait at once)
      minutes=$((minutes + 1)); [ $((minutes % 720)) = 0 ] && trim
    done
    [ -z "$stopping" ] && { echo "$(date '+%F %T') world.py ended, again in 30 s"; sleep 30; }
  done
  kill $chat $dog 2>/dev/null
  echo "$(date '+%F %T') stopped"
}

case "$1" in
  install) install_to "${2:?folder}" ;;
  start)
    running && { echo "already running, pid $(cat "$PIDFILE")"; exit 0; }
    [ -s "$INI" ] && [ -x "$(eqbot)" ] || { echo "no world.ini or no eqbot here: population.sh install <folder>"; exit 1; }
    mkdir -p "$LOGS"
    setsid nohup "$PWD/population.sh" run >> "$LOGS/population.log" 2>&1 < /dev/null &
    sleep 1; running && echo "started, pid $(cat "$PIDFILE")" || { echo "did not start: $LOGS/population.log"; exit 1; } ;;
  run) mkdir -p "$LOGS"; echo $$ > "$PIDFILE"; run; code=$?; rm -f "$PIDFILE"; exit $code ;;
  stop)
    running || { echo "not running"; exit 0; }
    kill "$(cat "$PIDFILE")"
    for i in $(seq 1 120); do running || { echo "stopped"; exit 0; }; sleep 1; done
    echo "still stopping after two minutes: $LOGS/population.log"; exit 1 ;;
  status)
    running && echo "running, pid $(cat "$PIDFILE")" || echo "not running"
    [ -s "$LOGS/world.log" ] && grep 'action=Population' "$LOGS/world.log" | tail -1
    for p in $(bots); do
      n=$(tr '\0' ' ' < "/proc/$p/cmdline" | awk '{print $6}')
      grep -a 'action=Status' "$LOGS/$n.log" 2>/dev/null | tail -1 | sed 's/^t=[0-9.]* bot=//; s/action=Status //' | cut -c1-110
    done
    du -sh "$LOGS" 2>/dev/null ;;
  *) sed -n '2,12p' "$0" | sed 's/^# \{0,1\}//'; exit 2 ;;
esac
