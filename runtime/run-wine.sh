#!/bin/bash
# Start/stop the EQClassic servers under Wine. Usage: ./run-wine.sh start|stop|status [zones]
#        ./run-wine.sh zone <port>: that zone process again, after a crash (bots/watchdog.py does it)
cd "$(dirname "$0")"
export WINEPREFIX=$HOME/.wine-eqc WINEDEBUG=-all
# The embedded Perl 5.12 (perl512.dll) needs its library (Symbol, strict, IO::Scalar...): ActivePerl's lib
# and site/lib from Dependencies.zip, in perl/. Without it every quest failed ("Undefined subroutine &main::eval_file").
export PERL5LIB="perl/lib;perl/site/lib"
IP=$(ip -4 route get 1.1.1.1 | awk '{for(i=1;i<=NF;i++) if($i=="src") print $(i+1)}')
ZONES=${2:-12}	# zone processes: one zone each; empty zones stay up 5 min (some 1 h), so 5 ran out (zone unavailable)
# Zone UDP ports start at 7000: on Linux, ports below 1024 need root (the .bat files use 1000).
zone() {	# <number>: the zone process on port 7000 + number
  setsid nohup wine ./zone.exe . "$IP" $((7000+$1)) 127.0.0.1 > logs/zone$1.log 2>&1 < /dev/null &
}
case "$1" in
  start)
    mkdir -p logs
    setsid nohup wine ./login.exe > logs/login.log 2>&1 < /dev/null &
    sleep 5
    setsid nohup wine ./world.exe > logs/world.log 2>&1 < /dev/null &
    sleep 8
    for i in $(seq 0 $((ZONES-1))); do
      zone $i
      sleep 3
    done ;;
  zone)
    [[ "$2" =~ ^70[0-9][0-9]$ ]] || { echo "which port? 7000 for the first zone"; exit 1; }
    ps -eo args | awk '$1 ~ /^([.]\/)?world[.]exe$/ {found=1} END {exit !found}' || { echo "world is not running: start"; exit 1; }
    ps -eo args | awk -v p="$2" '$1 ~ /^([.]\/)?zone[.]exe$/ && $4 == p {found=1} END {exit !found}' && { echo "zone $2 is running"; exit 1; }
    n=$((10#$2-7000))
    [ -s logs/zone$n.log ] && mv logs/zone$n.log "logs/crash-$(date +%Y%m%d-%H%M%S)-zone$n.log"	# what it said before it died
    zone $n ;;
  stop)
    /usr/lib/i386-linux-gnu/wine/wineserver -k 2>/dev/null
    # match the program name exactly, never a shell whose command line merely mentions it
    ps -eo pid,args | awk '$2 ~ /^([.]\/)?(login|world|zone)[.]exe$/ {print $1}' | xargs -r kill ;;
  status)
    ps -eo pid,args | awk '$2 ~ /^([.]\/)?(login|world|zone)[.]exe$/'	# zone.exe: started by world (autobootzones)
    ss -lntu | awk 'NR==1 || /:(5999|9000|7[01][0-9][0-9]) /' ;;
esac
