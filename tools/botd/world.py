#!/usr/bin/env python3
"""world: a living world (bots milestone 8, docs/bots-design.md 9).

Instead of a fleet that starts together and stops together, this keeps a population that follows
the hour of the day, as players do: few at night, most in the evening. Each bot plays a session of
random length (eqbot hunt), logs out, and comes back later. A bot that outgrew its zone walks to the
next one of its ladder at its next login (eqbot travel, then hunt there), and shops in that zone's
town (milestone 5).

    world.py [world.ini] [--dry-run HOURS]

world.ini (see world.ini.example):
    [world]   bots, first, host, password, eqbot, logs, session_minutes = MIN-MAX, tick_seconds,
              curve = 24 numbers, the share of the bots online at each hour (local time)
    [ladder]  <zone> = <min level>-<max level> <town zone or -> <merchant to try first or -> [camp x,y,z[,radius] or -] [size of its groups]
              [the camp of full groups or -] [their level or -] [how many leave for it together]
              (a second camp in the same zone: <zone>.<any name> = ...)
              in the order the bots climb it; they start in the first zone
    [people.<name>]  another people, elsewhere: bots, first, classes (what setup-accounts.sh makes of them), and its own
    [ladder.<name>]  ladder. The curve holds for each people: at every hour some of each are online

It never touches the database (setup-accounts.sh places the bots before the first run) and never
kills a bot: sessions end by themselves. One line per decision on stdout and in <logs>/world.log:
    t=<epoch> bot=world zone=- action=Start|End|Move|Population ...
--peoples prints who lives where, for population.sh: <name> <first> <bots> <classes or -> <first zone>.
--dry-run HOURS plays the schedule against a simulated clock without starting any bot (the test);
--verbose prints its decisions.
Stops on Ctrl-C or TERM; the bots already playing finish their session. On USR1 they log out now
(population.sh stop, before the servers are restarted).
"""
import collections
import configparser
import os
import random
import re
import shlex
import signal
import subprocess
import sys
import time

DEFAULT_CURVE = '0.15 0.10 0.10 0.05 0.05 0.05 0.10 0.15 0.20 0.25 0.30 0.35 0.40 0.40 0.40 0.45 0.50 0.60 0.80 1.00 1.00 0.90 0.60 0.30'
NAKED = 7	# fewer worn slots than this: it lost its equipment (eqbot.cpp, Worn)
HERE = os.path.dirname(os.path.abspath(__file__))


def bot_name(i):
    """bot_001 -> Botaa, as setup-accounts.sh and fleet.sh name them."""
    n = i - 1
    return 'Bot' + chr(97 + n // 26 % 26) + chr(97 + n % 26)


def load_lines(path):
    """zone -> [neighbour zones], from paths/zonelines.tsv (zone x y z range mode min max target)."""
    graph = collections.defaultdict(list)
    try:
        for line in open(path):
            f = line.split()
            if len(f) >= 9 and f[8] not in graph[f[0]]:
                graph[f[0]].append(f[8])
    except OSError:
        pass
    return graph


def route(graph, start, goal):
    """Zones to cross from start to goal (goal included), fewest changes; [] when there is no way."""
    if start == goal:
        return []
    seen, queue = {start: None}, collections.deque([start])
    while queue:
        z = queue.popleft()
        for n in graph.get(z, []):
            if n in seen:
                continue
            seen[n] = z
            if n == goal:
                path = [n]
                while seen[path[0]] != start:
                    path.insert(0, seen[path[0]])
                return path
            queue.append(n)
    return []


class Step:
    def __init__(self, key, spec):
        f = spec.split()
        lo, hi = f[0].split('-')
        self.key, self.zone = key, key.split('.')[0]	# several camps in one zone: innothule, innothule.frogs
        self.min, self.max = int(lo), int(hi)
        self.town = f[1] if len(f) > 1 and f[1] != '-' else ''
        self.npc = f[2] if len(f) > 2 and f[2] != '-' else ''
        self.camp = f[3] if len(f) > 3 and f[3] != '-' else ''
        self.party = int(f[4]) if len(f) > 4 and f[4] != '-' else 0	# the bots of this camp hunt in groups of up to so many
        self.party_camp = f[5] if len(f) > 5 and f[5] != '-' else ''	# a full group goes there, too hard for one
        self.party_level = int(f[6]) if len(f) > 6 and f[6] != '-' else 1	# from this level
        self.together = int(f[7]) if len(f) > 7 else 1	# nobody goes there alone: so many leave together, and come back together


class People:
    """The bots that share a ladder: the trolls of Innothule, the people of Qeynos."""
    def __init__(self, name, spec, ladder):
        self.name, self.ladder = name, ladder
        self.first, self.count = int(spec.get('first', '1')), int(spec.get('bots', '16'))
        self.classes = spec.get('classes', '').split()
        self.bots = [Bot(i, self) for i in range(self.first, self.first + self.count)]


class Bot:
    def __init__(self, index, people):
        self.index, self.name, self.account = index, bot_name(index), 'bot_%03d' % index
        self.people = people
        self.zone, self.level = people.ladder[0].zone, 1
        self.home = None	# the ladder step of its last hunt
        self.worn = None	# how many worn slots were taken at its last zone-in
        self.proc, self.until, self.back_at, self.sessions, self.strayed = None, 0, 0, 0, 0


class World:
    def __init__(self, cfg, dry=False):
        w = cfg['world'] if cfg.has_section('world') else {}
        self.dry = dry
        self.verbose = '--verbose' in sys.argv
        self.host = w.get('host', '127.0.0.1')
        self.password = w.get('password', 'botpass')
        self.eqbot = os.path.join(HERE, w.get('eqbot', '../../build-linux/bin/eqbot'))
        self.logs = os.path.join(HERE, os.environ.get('BOTD_LOGS') or w.get('logs', 'logs/world'))	# BOTD_LOGS: as fleet.sh
        lo, hi = w.get('session_minutes', '40-120').split('-')
        self.session = (int(lo), int(hi))
        self.tick = int(w.get('tick_seconds', '30'))
        self.curve = [float(x) for x in w.get('curve', DEFAULT_CURVE).split()]
        if len(self.curve) != 24:
            raise SystemExit('curve: 24 numbers, one per hour')
        def ladder(section):
            return [Step(z, s) for z, s in cfg[section].items()] if cfg.has_section(section) else [Step('innothule', '1-60')]
        self.called = []	# (bot, step, until): the rest of a company, one login a tick
        self.peoples = [People('world', w, ladder('ladder'))]
        for section in cfg.sections():
            if section.startswith('people.'):
                name = section.split('.', 1)[1]
                if not cfg.has_section('ladder.' + name):
                    raise SystemExit('[%s]: no [ladder.%s]' % (section, name))
                self.peoples.append(People(name, cfg[section], ladder('ladder.' + name)))
        self.lines = os.path.join(HERE, w.get('zonelines', 'paths/zonelines.tsv'))
        self.graph = load_lines(self.lines)
        self.bots = [b for p in self.peoples for b in p.bots]
        if len(set(b.index for b in self.bots)) != len(self.bots):
            raise SystemExit('two peoples share a bot: check first and bots')
        self.out = None
        if not dry:
            os.makedirs(self.logs, exist_ok=True)
            self.out = open(os.path.join(self.logs, 'world.log'), 'a')
            for b in self.bots:
                b.strayed = int(self.read_log(b))	# where an earlier run left it

    def say(self, now, action, **kv):
        line = 't=%.0f bot=world zone=- action=%s %s' % (now, action, ' '.join('%s=%s' % i for i in kv.items()))
        if self.dry and not self.verbose:
            return
        print(line, flush=True)
        if self.out:
            self.out.write(line + '\n')
            self.out.flush()

    def read_log(self, bot):
        """The zone and level of the bot's last zone-in, from its log; the zone it walked to since, if any (asked
        to leave during a trip to town, it stays there). True when it last woke up from a death in another zone than its camp's."""
        try:
            text = open(os.path.join(self.logs, bot.name + '.log'), errors='replace').read()
        except OSError:
            return False
        m = re.findall(r'bot=\S+ zone=(\S+) action=EnterZone .*?level=(\d+)', text)
        if m:
            bot.zone, bot.level = m[-1][0], int(m[-1][1])
        z = re.findall(r'action=(?:Zoned from=\S+ to=(\S+)|EnterZone)', text)
        if z and z[-1]:
            bot.zone = z[-1]
        w = re.findall(r'action=Worn count=(\d+)', text)
        if w:
            bot.worn = int(w[-1])
        e = re.findall(r'action=(Elsewhere|Worn) ', text)
        return bool(e) and e[-1] == 'Elsewhere'

    def step_for(self, bot):
        """The ladder step the bot should hunt in: the first whose top level it has not passed. The one it hunts in
        already while it is at most a level short of it: a death takes a level back, and its corpse is there.
        Without its equipment: the first step, the beginners' (there it may live), unless it goes back to a corpse
        in another zone (strayed)."""
        ladder = bot.people.ladder
        if bot.worn is not None and bot.worn < NAKED and not 0 < bot.strayed <= 3:
            return ladder[0]
        for s in ladder:
            if s.key == bot.home and s.min - 1 <= bot.level <= s.max:
                return s
        for s in ladder:
            if bot.level <= s.max:
                return s
        return ladder[-1]

    def wanted(self, now, people=None):
        """How many should be online at this hour: of one people, or in all."""
        if people is None:
            return sum(self.wanted(now, p) for p in self.peoples)
        return int(round(len(people.bots) * self.curve[time.localtime(now).tm_hour]))

    def company(self, bot, now):
        """Where this bot goes now, and until when. A step for companies (together): the place left in one that hunts there, until it
        leaves; or a new one, with bots that have rested, called now; else its place is one step below. Never one more than a full
        company: the group has no place for it, it would hunt alone. Back from a death there it needs only one other."""
        step, until = self.step_for(bot), now + random.randint(*self.session) * 60
        if step.together < 2:
            return step, until
        there = [b for b in bot.people.bots if b is not bot and b.proc is not None and b.home == step.key and b.until - now >= 20 * 60]
        there += [c[0] for c in self.called if c[1] is step and c[0] is not bot]
        companies = []	# those who leave at the same time
        for b in sorted(there, key=lambda b: b.until):
            if companies and b.until - companies[-1][0].until < 300:
                companies[-1].append(b)
            else:
                companies.append([b])
        rested = [b for b in bot.people.bots if b is not bot and b.proc is None and b not in there and now >= b.back_at and self.step_for(b) is step]
        rested.sort(key=lambda b: (b.back_at, b.index))
        for c in sorted(companies, key=len, reverse=True) + [[]]:
            missing = step.together - 1 - len(c)	# besides this one
            if missing < 0:
                continue
            if bot.strayed and c:
                missing = 0
            if missing <= len(rested):
                until = c[0].until if c else until
                for b in rested[:missing]:
                    b.until = until
                    self.called.append((b, step, until))
                return step, until
        ladder = bot.people.ladder
        return ladder[max(0, ladder.index(step) - 1)], until

    def start(self, bot, now, called=None):
        step, until = called or self.company(bot, now)
        seconds = max(60, int(until - now))
        legs = route(self.graph, bot.zone, step.zone) if step.zone != bot.zone else []
        if step.zone != bot.zone and not legs:
            self.say(now, 'Move', bot=bot.name, result='no_route', **{'from': bot.zone, 'to': step.zone})
            here = [s for s in bot.people.ladder if s.zone == bot.zone]	# stay where it is
            step = next((s for s in here if bot.level <= s.max), here[-1] if here else step)
        bot.until, bot.sessions, bot.home = now + seconds, bot.sessions + 1, step.key
        self.say(now, 'Start', bot=bot.name, level=bot.level, zone=step.key, minutes=seconds // 60, town=step.town or '-')
        if legs:
            self.say(now, 'Move', bot=bot.name, level=bot.level, route=','.join(legs), **{'from': bot.zone})
        if self.dry:
            bot.proc = True
            bot.zone = step.zone
            return
        # its camp: a point of the ladder, or where the bot is bound. Awake in another zone, it stops (code 3)
        env = dict(os.environ, EQBOT_LFG='1', EQBOT_CAMP=step.zone + (':' + step.camp if step.camp else ''))
        env['EQBOT_CORPSES'] = os.path.join(self.logs, bot.name + '.corpses')	# what its corpses hold, kept between sessions
        for k in ('EQBOT_PARTY', 'EQBOT_PARTY_CAMP', 'EQBOT_PARTY_LEVEL'):
            env.pop(k, None)
        if step.party > 1 and bot.level >= step.party_level:
            env['EQBOT_PARTY'] = str(step.party)
            if step.party_camp:
                env['EQBOT_PARTY_CAMP'], env['EQBOT_PARTY_LEVEL'] = step.party_camp, str(step.party_level)
        if step.town:
            env['EQBOT_TOWN'] = step.town
        if step.npc:
            env['EQBOT_TOWN_NPC'] = step.npc
        hunt = [self.eqbot, 'hunt', self.host, bot.account, self.password, bot.name, str(seconds)]
        log = open(os.path.join(self.logs, bot.name + '.log'), 'a')
        if legs:
            # walk there first; the hunt's own login retries wait out World's minute after the travel session
            travel = [self.eqbot, 'travel', self.host, bot.account, self.password, bot.name, ','.join(legs), self.lines]
            cmd = ['/bin/sh', '-c', ' '.join(shlex.quote(a) for a in travel) + ' ; exec ' + ' '.join(shlex.quote(a) for a in hunt)]
        else:
            cmd = hunt
        bot.proc = subprocess.Popen(cmd, stdout=log, stderr=subprocess.STDOUT, env=env, cwd=HERE, start_new_session=True)

    def reap(self, now):
        for b in self.bots:
            if b.proc is None:
                continue
            done = now >= b.until if self.dry else b.proc.poll() is not None
            if not done:
                continue
            elsewhere = not self.dry and b.proc.returncode == 3
            b.proc = None
            if not self.dry:
                self.read_log(b)
            # away for a while: a short break more often than a long one
            away = random.choice([10, 20, 30, 60, 120])
            # died and bound in another zone: back at once (World refuses a login for a minute), three times at most
            b.strayed = b.strayed + 1 if elsewhere else 0
            if 0 < b.strayed <= 3:
                away = 1
            b.back_at = now + away * 60
            self.say(now, 'End', bot=b.name, zone=b.zone, level=b.level, sessions=b.sessions, away=away)

    def step(self, now):
        self.reap(now)
        while self.called:	# they leave with the one that was started, whatever the hour asks
            bot, step, until = self.called.pop(0)
            if bot.proc is None:
                self.start(bot, now, (step, until))
                return sum(b.proc is not None for b in self.bots), self.wanted(now)
        lacking = []
        for p in self.peoples:
            # back from a death in another zone: its place is kept, and it goes before all others, to its corpse and its company
            back = [b for b in p.bots if b.proc is None and 0 < b.strayed <= 3]
            ready = [b for b in back if now >= b.back_at]
            if ready:
                self.start(min(ready, key=lambda b: (b.back_at, b.index)), now)
                return sum(b.proc is not None for b in self.bots), self.wanted(now)
            online = sum(b.proc is not None for b in p.bots) + len(back)
            if online < self.wanted(now, p):
                lacking.append((online / self.wanted(now, p), p))
        if lacking:
            p = min(lacking, key=lambda l: l[0])[1]	# the people that lacks the most; one login a tick
            rested = [b for b in p.bots if b.proc is None and now >= b.back_at]
            pool = rested or [b for b in p.bots if b.proc is None]	# the hour asks for more than have rested
            if pool:
                self.start(min(pool, key=lambda b: (b.back_at, b.index)), now)
        return sum(b.proc is not None for b in self.bots), self.wanted(now)

    def send_home(self, wait=90):
        """TERM to every bot playing (eqbot hunt logs out), KILL to who is still there after `wait` s."""
        for sig, patience in ((signal.SIGTERM, wait), (signal.SIGKILL, 5)):
            left = [b for b in self.bots if b.proc is not None and b.proc.poll() is None]
            for b in left:
                try:
                    os.killpg(b.proc.pid, sig)	# its own session: the travel, the shell and the hunt
                except ProcessLookupError:
                    pass
            until = time.time() + patience
            while time.time() < until and any(b.proc.poll() is None for b in left):
                time.sleep(0.2)

    def run(self):
        stop = [False]
        home = [False]
        signal.signal(signal.SIGTERM, lambda *a: stop.__setitem__(0, True))

        def leave(*a):
            stop[0] = home[0] = True
        signal.signal(signal.SIGUSR1, leave)
        last_report = 0
        try:
            while not stop[0]:
                now = time.time()
                online, want = self.step(now)
                if now - last_report >= 600:
                    of = {p.name: sum(b.proc is not None for b in p.bots) for p in self.peoples[1:]}
                    self.say(now, 'Population', online=online, wanted=want, hour=time.localtime(now).tm_hour, **of)
                    last_report = now
                until = now + self.tick
                while time.time() < until and not stop[0]:
                    time.sleep(0.5)
        except KeyboardInterrupt:
            pass
        if home[0]:
            self.send_home()
            self.reap(time.time())
        self.say(time.time(), 'Stop', online=sum(b.proc is not None for b in self.bots))

    def dry_run(self, hours, start=None):
        """Plays `hours` of the schedule; returns {hour of day: highest number online}."""
        now = start if start is not None else time.mktime(time.localtime()[:3] + (0, 0, 0, 0, 0, -1))
        end, peak = now + hours * 3600, collections.defaultdict(int)
        while now < end:
            online, _ = self.step(now)
            h = time.localtime(now).tm_hour
            peak[h] = max(peak[h], online)
            now += self.tick
        return peak


def main():
    args = [a for a in sys.argv[1:] if not a.startswith('--')]
    cfg = configparser.ConfigParser()
    cfg.optionxform = str
    cfg.read(args[0] if args else os.path.join(HERE, 'world.ini'))
    if '--peoples' in sys.argv:
        for p in World(cfg, dry=True).peoples:
            print(p.name, p.first, p.count, ','.join(p.classes) or '-', p.ladder[0].zone)
        return 0
    if '--dry-run' in sys.argv:
        hours = float(sys.argv[sys.argv.index('--dry-run') + 1])
        w = World(cfg, dry=True)
        peak = w.dry_run(hours)
        print('online at most, by hour: ' + ' '.join('%02d:%d' % (h, peak[h]) for h in sorted(peak)))
        return 0
    World(cfg).run()
    return 0


if __name__ == '__main__':
    sys.exit(main())
