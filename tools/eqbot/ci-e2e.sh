#!/bin/bash
# End-to-end smoke test: the Win32 servers under Wine + MariaDB, driven by eqbot.
#
#   tools/eqbot/ci-e2e.sh <server dir> <eqbot binary>
#
# <server dir> is a `cmake --install` layout (the CI artifact eqclassic-server-Release).
# Needs wine (32-bit), docker, and the sql/eqclassic_db submodule. Runs MariaDB in a container
# on 127.0.0.1:3306 (the old client library needs no TLS and no strict mode, see docs/RUNBOOK.md),
# imports the dump and sql/patches, creates a login account, starts login, world and one dynamic
# zone, then: eqbot login, create, play, and play again (the second session is refused with
# "Error 1018: active character" when the zone fails to log the first one out).
# Then MariaDB restarts under the servers, and what follows checks they load and save characters again.
# Last, a step and a dropped link: the next session must start where the last one ended.
set -euo pipefail

SERVER=$(realpath "$1")
EQBOT=$(realpath "$2")
REPO=$(cd "$(dirname "$0")/../.." && pwd)
DB_CONTAINER=eqc-ci-db
LS_USER=ci
LS_PASS=ci
CHAR=Qcibot
export WINEDEBUG=-all WINEPREFIX=${WINEPREFIX:-$HOME/.wine-eqc-ci}

db() { docker exec -i "$DB_CONTAINER" mariadb --skip-ssl -uroot -proot "$@"; }

stop_servers() {
  wineserver -k 2>/dev/null || true
}

show_logs() {
  for f in "$SERVER"/logs/*.log; do
    echo "::group::$(basename "$f")"
    tail -n 80 "$f" || true
    echo "::endgroup::"
  done
}

trap 'status=$?; stop_servers; if [ $status -ne 0 ]; then show_logs; fi; exit $status' EXIT

echo "== MariaDB"
docker rm -f "$DB_CONTAINER" >/dev/null 2>&1 || true
docker run -d --name "$DB_CONTAINER" -p 127.0.0.1:3306:3306 -e MARIADB_ROOT_PASSWORD=root \
  mariadb:11.8 --skip-ssl --sql-mode=NO_ENGINE_SUBSTITUTION \
  --character-set-server=latin1 --collation-server=latin1_swedish_ci >/dev/null
# The image first runs a temporary server (port 0) to initialise, then restarts: wait for the
# real one, listening on 3306, or the first statements can hit the restart.
for _ in $(seq 90); do
  docker logs "$DB_CONTAINER" 2>&1 | grep -q 'ready for connections.*port: 3306' && break
  sleep 2
done
db -e "SELECT 1" >/dev/null
db -e "CREATE DATABASE eqclassic CHARACTER SET latin1;
       CREATE USER 'eqc'@'%' IDENTIFIED BY 'eqc';
       GRANT ALL ON eqclassic.* TO 'eqc'@'%';"
echo "importing the dump..."
cat "$REPO"/sql/eqclassic_db/sql/*.sql | db eqclassic
for p in "$REPO"/sql/patches/*.sql; do
  echo "patch $(basename "$p")"
  db eqclassic < "$p"
done
db eqclassic -e "INSERT INTO login_accounts (name, password, lsadmin, lsstatus, worldadmin, user_active)
                 VALUES ('$LS_USER', SHA1('$LS_PASS'), 0, 0, '0', '1');"

echo "== Server configuration"
cd "$SERVER"
mkdir -p logs
printf '[Database]\nhost=127.0.0.1\nuser=eqc\npass=eqc\ndata=eqclassic\n' > db.ini
printf '[LoginServer]\nloginserver=127.0.0.1\nworldname=EverQuest Classic\naccount=\npassword=\nlocked=false\nworldaddress=127.0.0.1\nloginport=5999\n\n[LoginConfig]\nServerMode=Standalone\nServerPort=5999\n' > LoginServer.ini

echo "== Wine prefix"
wineboot --init >/dev/null 2>&1 || true

echo "== Starting login, world, zone"
wine ./login.exe > logs/login.log 2>&1 < /dev/null &
sleep 5
wine ./world.exe > logs/world.log 2>&1 < /dev/null &
sleep 8
# Dynamic zone on UDP 7000 (ports below 1024 need root on Linux).
wine ./zone.exe . 127.0.0.1 7000 127.0.0.1 > logs/zone0.log 2>&1 < /dev/null &

# Ready when world is listed by the login server with a status answer.
ready=0
for _ in $(seq 30); do
  if "$EQBOT" login 127.0.0.1 "$LS_USER" "$LS_PASS" > logs/eqbot-wait.log 2>&1; then
    ready=1
    break
  fi
  sleep 4
done
if [ $ready -ne 1 ]; then
  echo "servers not ready:"
  cat logs/eqbot-wait.log
  exit 1
fi

echo "== eqbot"
"$EQBOT" login 127.0.0.1 "$LS_USER" "$LS_PASS"
"$EQBOT" create 127.0.0.1 "$LS_USER" "$LS_PASS" "$CHAR"
"$EQBOT" play 127.0.0.1 "$LS_USER" "$LS_PASS" "$CHAR"
sleep 5
echo "-- second session (the first one must have been logged out)"
"$EQBOT" play 127.0.0.1 "$LS_USER" "$LS_PASS" "$CHAR"
echo "-- in-zone scenarios (GM commands, items; no quest pack here, so no hail)"
db eqclassic -e "UPDATE account SET status = 255 WHERE lsaccount_id = (SELECT id FROM login_accounts WHERE name = '$LS_USER');"
db eqclassic -e "SELECT id, name, lsaccount_id, status FROM account;"
sleep 5
# Bound at -31,230 in the zone the servers run: the zone name at 2844, then y, x, z (floats at 3832, 3852, 3872)
db eqclassic -e "UPDATE character_ SET profile = INSERT(INSERT(INSERT(INSERT(profile, 2845, 20, RPAD('grobb', 20, '\\0')),
                 3833, 4, UNHEX('00006643')), 3853, 4, UNHEX('0000F8C1')), 3873, 4, UNHEX('00008040')) WHERE name = '$CHAR';"
EQBOT_HAIL=- EQBOT_DEATH=1 "$EQBOT" test 127.0.0.1 "$LS_USER" "$LS_PASS" "$CHAR"
echo "-- the database restarts under the running servers (a package update does it): they must reconnect by themselves"
sleep 5
docker restart "$DB_CONTAINER" >/dev/null
for _ in $(seq 30); do
  db -e "SELECT 1" >/dev/null 2>&1 && break
  sleep 1
done
sleep 12	# World and Zone ping the database every 10 s
echo "-- back at the bind point after leaving dead; then the position kept when the link drops without camping"
EQBOT_MOVE=30 "$EQBOT" play 127.0.0.1 "$LS_USER" "$LS_PASS" "$CHAR" | tee logs/eqbot-move.log
woke=$(sed -n 's/.*position *\([^,]*,[^,]*\),.*/\1/p' logs/eqbot-move.log | head -1)
if [ "$woke" != "-31,230" ]; then
  echo "the dead did not come back at the bind point: '$woke' instead of -31,230"
  exit 1
fi
sleep 5
"$EQBOT" play 127.0.0.1 "$LS_USER" "$LS_PASS" "$CHAR" | tee logs/eqbot-moved.log
moved=$(sed -n 's/.*moved *to \([^,]*,[^,]*\),.*/\1/p' logs/eqbot-move.log)
now=$(sed -n 's/.*position *\([^,]*,[^,]*\),.*/\1/p' logs/eqbot-moved.log)
if [ -z "$moved" ] || [ "$moved" != "$now" ]; then
  echo "position not saved: moved to '$moved', back at '$now'"
  exit 1
fi
echo "-- and the height kept by a session that never moved"
sleep 5
"$EQBOT" play 127.0.0.1 "$LS_USER" "$LS_PASS" "$CHAR" | tee logs/eqbot-still.log
before=$(sed -n 's/.*position *\([^ ]*\)$/\1/p' logs/eqbot-moved.log)
after=$(sed -n 's/.*position *\([^ ]*\)$/\1/p' logs/eqbot-still.log)
if [ -z "$before" ] || [ "$before" != "$after" ]; then
  echo "position changed by a session that did not move: '$before', then '$after'"
  exit 1
fi
echo "-- the people of Qeynos (setup-accounts.sh): ten characters made and placed, and a cleric that scribes its first spell"
mkdir -p bin
printf '#!/bin/sh\nexec docker exec -i %s mariadb "$@"\n' "$DB_CONTAINER" > bin/mysql	# (the runner has no client that takes these options)
chmod +x bin/mysql
echo "83 508 -6" > logs/start.txt
PATH=$PWD/bin:$PATH EQBOT=$EQBOT BOTD_BIND=1 BOTD_FIRST=56 BOTD_CLASSES=warrior,cleric,paladin,ranger,druid,monk,rogue,wizard,halfelf-ranger,halfelf-druid \
  "$REPO/tools/botd/setup-accounts.sh" 10 qeytoqrg "$PWD/logs/start.txt"
made=$(db eqclassic -N -e "SELECT GROUP_CONCAT(ORD(SUBSTRING(profile, 57, 1)), ':', ORD(SUBSTRING(profile, 59, 1)) ORDER BY name SEPARATOR ' ') FROM character_
                           WHERE name BETWEEN 'Botcd' AND 'Botcm' AND SUBSTRING(profile, 2425, 9) = 'qeytoqrg\\0' AND SUBSTRING(profile, 2845, 9) = 'qeytoqrg\\0';")
echo "race:class $made"
if [ "$made" != "1:1 1:2 1:3 1:4 1:6 1:7 1:9 1:12 7:4 7:6" ]; then
  echo "not the ten characters asked for"
  exit 1
fi
wine ./zone.exe . 127.0.0.1 7005 127.0.0.1 > logs/zone-qeytoqrg.log 2>&1 < /dev/null &
hills=$!
sleep 12
"$EQBOT" hunt 127.0.0.1 bot_057 botpass Botce 60 > logs/eqbot-qeynos.log 2>&1 || true
grep -m3 'zone=qeytoqrg action=EnterZone\|action=Scribe\|action=Memorize' logs/eqbot-qeynos.log || true
if ! grep -q 'zone=qeytoqrg action=EnterZone' logs/eqbot-qeynos.log || ! grep -q 'action=Scribe' logs/eqbot-qeynos.log; then
  cat logs/eqbot-qeynos.log
  exit 1
fi
kill $hills || true
place() {	# <zone> <x> <y> <z> <characters, quoted>: in the profile y, x, z at 2408 and the zone's name at 2424
  db eqclassic -e "UPDATE character_ SET zonename = '', profile = INSERT(INSERT(profile, 2409, 12, UNHEX('$(python3 -c "import struct; print(struct.pack('<3f', $3, $2, $4).hex())")')),
                   2425, 15, RPAD('$1', 15, '\\0')) WHERE name IN ($5);"
}
echo "-- a new character gets one guild letter, that of its city and its god (patch 037), and the client is given it (039)"
born() {	# <account> <name> <race> <class> <deity> <first zone> <what the packs must hold, item or item x charges> <weapon>:<its model>
  sleep 3
  EQBOT_RACE=$3 EQBOT_CLASS=$4 EQBOT_DEITY=$5 EQBOT_ZONE=$6 "$EQBOT" create 127.0.0.1 "$1" botpass "$2" > logs/eqbot-create.log || { cat logs/eqbot-create.log; exit 1; }
  local has
  has=$(db eqclassic -N -e "SELECT HEX(profile) FROM character_ WHERE name = '$2'" | python3 -c "
import struct, sys
p = bytes.fromhex(sys.stdin.read().strip())
items = [(struct.unpack_from('<H', p, 168 + 2 * k)[0], p[348 + 10 * k + 2]) for k in range(22, 30)]
print(*('%d%s' % (i, 'x%d' % n if n and i in (9990, 9991) else '') for i, n in items if i not in (0, 0xffff)))")
  echo "$2 ($3 $4, god $5, $6): $has"
  [ "$has" = "$7" ] || { echo "expected: $7"; exit 1; }
  # in game (the zone that runs is Grobb): an item the servers do not know arrives as item 0
  place grobb 230 -31 4 "'$2'"
  sleep 3
  EQBOT_VERBOSE=1 "$EQBOT" play 127.0.0.1 "$1" botpass "$2" > logs/eqbot-born.log || { cat logs/eqbot-born.log; exit 1; }
  local got model
  got=$(sed -n 's/^\[ OK \] packs *//p' logs/eqbot-born.log)
  model=$(sed -n "s/^ *item *${8%:*}  slot .* model \([^ ]*\) .*/\1/p" logs/eqbot-born.log)
  echo "   in game: $got, weapon ${8%:*} shown as $model"
  [ "$got" = "$(echo "$7" | sed 's/x[0-9]*//g')" ] || { echo "not what the packs hold"; exit 1; }
  [ "$model" = "${8#*:}" ] || { echo "expected ${8#*:} (patch 038)"; exit 1; }
}
born bot_056 Qciletone human   cleric 207 qeynos   "9990x5 9991x5 9999 9993 9985 18715 9979" 9999:IT18
born bot_057 Qcilettwo human   wizard 201 qcat     "9982 9990x5 9991x5 9997 9986 9988 18852" 9997:IT5
born bot_058 Qcilettri human   wizard 396 freportw "9990x5 9991x5 9997 9986 9988 18739 9979" 9997:IT5
born bot_059 Qciletfor halfelf rogue  396 gfaydark "9990x5 9991x5 9997 18784" 9997:IT5
echo "-- a weapon taken back from our corpse hits like a weapon"
sleep 5
"$EQBOT" wield 127.0.0.1 "$LS_USER" "$LS_PASS" "$CHAR"
echo "-- items do what they say: a weapon's spell, a worn one, and one per character"
sleep 5
place grobb 230 -31 4 "'$CHAR'"
# dexterity 255 (at 126 in the profile): the weapon's spell goes off twice a minute; and a merchant that sells the weapon
db eqclassic -e "UPDATE character_ SET profile = INSERT(profile, 127, 1, UNHEX('FF')) WHERE name = '$CHAR';
                 INSERT INTO merchantlist (merchantid, slot, item, stack) SELECT merchantid, MAX(slot) + 1, 6692, 0 FROM merchantlist WHERE merchantid = 52014 GROUP BY merchantid;"
EQBOT_SHOP_NPC=Kagbkek "$EQBOT" effects 127.0.0.1 "$LS_USER" "$LS_PASS" "$CHAR" | tee logs/eqbot-effects.log
grep -q '^\[ OK \] a second one bought' logs/eqbot-effects.log || { echo "the merchant was not tried"; exit 1; }
echo "-- nobody is in two groups, and a group ended in another zone is ended here too"
for n in 2 3; do
  db eqclassic -e "INSERT INTO login_accounts (name, password, lsadmin, lsstatus, worldadmin, user_active) VALUES ('$LS_USER$n', SHA1('$LS_PASS'), 0, 0, '0', '1');
                   INSERT INTO account (name, password, status, lsaccount_id) SELECT name, '', 0, id FROM login_accounts WHERE name = '$LS_USER$n';"
  sleep 3
done
sleep 2
"$EQBOT" create 127.0.0.1 "${LS_USER}2" "$LS_PASS" Qcibottwo > logs/eqbot-create.log || { cat logs/eqbot-create.log; exit 1; }
sleep 3
"$EQBOT" create 127.0.0.1 "${LS_USER}3" "$LS_PASS" Qcibottri > logs/eqbot-create.log || { cat logs/eqbot-create.log; exit 1; }
three() { "$EQBOT" group 127.0.0.1 "$LS_PASS" "$LS_USER:$CHAR" "${LS_USER}2:Qcibottwo" "${LS_USER}3:Qcibottri" > logs/eqbot-group.log 2>&1 && grep -A9 'in zone.*Qcibottri' logs/eqbot-group.log || { cat logs/eqbot-group.log; exit 1; }; }
place grobb 230 -31 4 "'$CHAR', 'Qcibottwo', 'Qcibottri'"
sleep 3
three
wine ./zone.exe . 127.0.0.1 7003 127.0.0.1 > logs/zone-innothule.log 2>&1 < /dev/null &
sleep 12
place innothule 214 1556 -25 "'$CHAR'"
db eqclassic -e "UPDATE character_ SET GID = 900, groupleader = (name = '$CHAR') WHERE name IN ('$CHAR', 'Qcibottwo');"
three
place grobb 230 -31 4 "'$CHAR'"
echo "-- three hundred lines of chat cost the zone no memory"
sleep 5
zone_kb() { ps -eo pid,args | awk '/zone[.]exe/ {print $1}' | while read -r p; do awk '/RssAnon/{print $2}' "/proc/$p/status"; done | sort -n | tail -1; }
"$EQBOT" chat 127.0.0.1 "$LS_USER" "$LS_PASS" "$CHAR" 20	# (the zone is up and has loaded what it needs)
sleep 5
kb_before=$(zone_kb)
"$EQBOT" chat 127.0.0.1 "$LS_USER" "$LS_PASS" "$CHAR" 300
kb_after=$(zone_kb)
echo "zone: $kb_before kB before, $kb_after kB after"
if [ -z "$kb_before" ] || [ $((kb_after - kb_before)) -gt 20000 ]; then	# (72 MB when each line kept a list of guilds)
  echo "the zone grew by $((kb_after - kb_before)) kB"
  exit 1
fi
echo "-- zones given back their monsters of the era (patches 032 to 034): the zone loads them all"
visit() {	# <zone> <x> <y> <z> <least number of NPCs at the entrance> <a name that must be there> <port>
  wine ./zone.exe . 127.0.0.1 "$7" 127.0.0.1 > "logs/zone-$1.log" 2>&1 < /dev/null &
  sleep 12
  # the profile's place: y, x, z at 2408 and the zone's name at 2424
  db eqclassic -e "UPDATE character_ SET zonename = '', profile = INSERT(INSERT(profile, 2409, 12, UNHEX('$(python3 -c "import struct,sys; print(struct.pack('<3f', $3, $2, $4).hex())")')),
                   2425, 15, RPAD('$1', 15, '\\0')) WHERE name = '$CHAR';"
  "$EQBOT" hunt 127.0.0.1 "$LS_USER" "$LS_PASS" "$CHAR" 40 > "logs/eqbot-$1.log" 2>&1 || true
  local n
  n=$(sed -n "s/.*zone=$1 action=EnterZone .*npcs=\([0-9]*\).*/\1/p" "logs/eqbot-$1.log" | head -1)
  echo "$1: ${n:-no} NPCs, $(grep -c "$6" "logs/eqbot-$1.log") lines about $6"
  if [ "${n:-0}" -lt "$5" ]; then cat "logs/eqbot-$1.log"; exit 1; fi
}
sleep 5
visit cazicthule -62 71 4 190 a_lizard 7001
visit feerrott 905 1051 22 250 . 7002
visit eastwastes -4296 -5049 147 300 . 7004
echo "== end-to-end OK"
