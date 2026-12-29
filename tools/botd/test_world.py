#!/usr/bin/env python3
"""Checks world.py (milestone 8) without servers or bots: the schedule against a simulated clock,
the routes over the zone lines, the ladder. Exit 1 on failure."""
import configparser
import os
import random
import sys
import tempfile
import time

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import world  # noqa: E402

failures = 0


def check(ok, what):
    global failures
    print('[ OK ]' if ok else '[FAIL]', what)
    failures += 0 if ok else 1


def main():
    random.seed(7)
    cfg = configparser.ConfigParser()
    cfg.optionxform = str
    cfg.read_string('[world]\nbots = 16\nsession_minutes = 40-120\n[ladder]\ninnothule = 1-7 grobb Ootok\nfeerrott = 8-14 - -\n')
    check(world.bot_name(1) == 'Botaa' and world.bot_name(52) == 'Botbz', 'bot names as setup-accounts.sh makes them')

    w = world.World(cfg, dry=True)
    midnight = time.mktime(time.localtime()[:3] + (0, 0, 0, 0, 0, -1))
    peak = w.dry_run(48, midnight)
    check(peak[4] <= 3, 'night: at most 3 of 16 online at 4 h (%d)' % peak[4])
    check(peak[20] >= 14, 'evening: at least 14 of 16 online at 20 h (%d)' % peak[20])
    check(all(peak[h] <= 16 for h in peak), 'never more bots than there are')
    check(all(b.sessions >= 2 for b in w.bots), 'every bot played more than once in two days (least: %d)' % min(b.sessions for b in w.bots))

    g = w.graph
    check(world.route(g, 'innothule', 'feerrott') == ['feerrott'], 'route: Innothule -> Feerrott is one zone line')
    check(world.route(g, 'qeynos2', 'blackburrow') == ['qeytoqrg', 'blackburrow'], 'route: North Qeynos -> Blackburrow through the Qeynos Hills')
    check(world.route(g, 'innothule', 'nowhere') == [], 'route: none to a zone that is not there')

    bot = w.bots[0]
    bot.zone, bot.level = 'innothule', 5
    check(w.step_for(bot).zone == 'innothule', 'ladder: level 5 hunts in Innothule')
    bot.level = 9
    check(w.step_for(bot).zone == 'feerrott' and w.step_for(bot).town == '', 'ladder: level 9 moves to the Feerrott')
    bot.home, bot.level = 'feerrott', 7
    check(w.step_for(bot).zone == 'feerrott', 'ladder: a level lost by dying, still in the Feerrott')
    bot.level = 6
    check(w.step_for(bot).zone == 'innothule', 'ladder: two levels short, back to Innothule')
    bot.level = 40
    check(w.step_for(bot).zone == 'feerrott', 'ladder: past the last step, the last zone')
    # several camps in one zone, and the bots without equipment
    many = world.World(cfg, dry=True)
    many.peoples[0].ladder = [world.Step(k, v) for k, v in (('innothule', '1-4 grobb'), ('innothule.frogs', '5-7 grobb Ootok 1,2,3'), ('sro', '8-10 innothule,grobb'))]
    bot = many.bots[0]
    bot.home, bot.level = None, 6
    step = many.step_for(bot)
    check((step.key, step.zone, step.camp) == ('innothule.frogs', 'innothule', '1,2,3'), 'ladder: a second camp in the same zone')
    check([world.Step('a', v).party for v in ('1-4 grobb', '1-4 grobb Ootok 1,2,3', '1-4 grobb Ootok 1,2,3 3', '1-4 - - - 6')] == [0, 0, 3, 6]
          and world.Step('a', '1-4 - - - 6').camp == '', 'ladder: a camp for groups')
    s = world.Step('a', '1-12 grobb Ootok - 3 4,5,6 8')
    check((s.camp, s.party, s.party_camp, s.party_level) == ('', 3, '4,5,6', 8), 'ladder: a camp where only full groups go')
    bot.home, bot.level = 'innothule.frogs', 4
    check(many.step_for(bot).key == 'innothule.frogs', 'ladder: a level lost by dying, still at the same camp')
    bot.worn = 2
    check(many.step_for(bot).key == 'innothule', 'ladder: without its equipment, back to the first camp')
    bot.home, bot.level, bot.strayed = 'sro', 8, 1
    check(many.step_for(bot).key == 'sro', 'ladder: without its equipment but its corpse in another zone: back there')
    bot.worn, bot.strayed = 9, 0
    check(many.step_for(bot).key == 'sro' and many.step_for(bot).town == 'innothule,grobb', 'ladder: equipped, its own camp')
    # a camp where nobody goes alone: three leave together, for the same time; the others play one step below
    hard = configparser.ConfigParser()
    hard.optionxform = str
    hard.read_string('[world]\nbots = 16\nsession_minutes = 40-120\n[ladder]\ninnothule = 1-10 grobb Ootok\nfeerrott = 11-14 innothule,grobb Ootok 1,2,3 3 - - 3\n')
    s = world.World(hard, dry=True)
    p = s.peoples[0]
    check((p.ladder[1].party_level, p.ladder[1].party_camp, p.ladder[1].together, p.ladder[0].together) == (1, '', 3, 1), 'together: the last word of a step')
    noon = midnight + 12 * 3600
    a = p.bots
    for b in a:
        b.back_at = noon + 9 * 3600
    a[0].level, a[0].back_at = 11, noon
    s.start(a[0], noon)
    check(a[0].home == 'innothule' and not s.called, 'together: alone, it stays one step below')
    a[0].proc = None
    for b in a[:4]:
        b.level, b.back_at = 11, noon
    s.start(a[0], noon)
    check(a[0].home == 'feerrott' and [c[0] for c in s.called] == [a[1], a[2]], 'together: two that have rested are called')
    s.step(noon + 30)
    s.step(noon + 60)
    check([b.home for b in a[:4]] == ['feerrott'] * 3 + [None] and max(b.until for b in a[:3]) - min(b.until for b in a[:3]) < 2, 'together: one login a tick, all until the same time')
    s.start(a[3], noon + 90)
    check(a[3].home == 'innothule', 'together: a fourth would be alone, it stays one step below')
    a[3].proc = a[1].proc = None
    a[1].back_at = noon + 9 * 3600
    s.start(a[3], noon + 90)
    check(a[3].home == 'feerrott' and abs(a[3].until - a[0].until) < 2, 'together: it takes the place of one that left, until they leave')
    a[1].proc = True
    a[2].proc = a[3].proc = None
    a[3].strayed, a[2].back_at = 1, noon + 9 * 3600
    check(s.company(a[3], noon + 120)[0].key == 'feerrott', 'together: back from a death, two are there: it goes back')
    a[1].proc = None
    a[1].back_at = noon + 9 * 3600
    check(s.company(a[3], noon + 120)[0].key == 'feerrott', 'together: back from a death, one is enough')
    a[0].proc = None
    a[0].back_at = noon + 9 * 3600
    check(s.company(a[3], noon + 120)[0].key == 'innothule', 'together: back from a death, nobody there: it stays')
    s = world.World(hard, dry=True)
    for b in s.bots:
        b.level = 11 if b.index % 4 else 9
    now, alone, there = midnight, 0, 0
    while now < midnight + 48 * 3600:
        s.step(now)
        n = sum(b.proc is not None and b.home == 'feerrott' for b in s.bots)
        there, alone = there + (n > 0), alone + (n % 3 > 0)
        now += s.tick
    check(there > 2000 and alone < .03 * there, 'together: in two days, somebody there for %d half-minutes, not by threes for %d' % (there, alone))
    # back from a death in another zone: before the others, and nobody takes its place meanwhile
    s = world.World(hard, dry=True)
    s.step(noon)
    s.step(noon + 30)
    while sum(b.proc is not None for b in s.bots) < s.wanted(noon):
        s.step(noon + 60)
    dead = next(b for b in s.bots if b.proc is not None)
    dead.proc, dead.strayed, dead.back_at = None, 1, noon + 120
    s.step(noon + 90)
    check(dead.proc is None and sum(b.proc is not None for b in s.bots) == s.wanted(noon) - 1, 'strayed: its place is kept')
    s.step(noon + 120)
    check(dead.proc is not None, 'strayed: back in a minute, before those who never played')
    # two peoples: each on its own ladder, and some of each online at every hour
    both = configparser.ConfigParser()
    both.optionxform = str
    both.read_string('[world]\nbots = 16\n[ladder]\ninnothule = 1-12 grobb Ootok\n[people.qeynos]\nfirst = 56\nbots = 8\n'
                     'classes = warrior cleric halfelf-ranger\n[ladder.qeynos]\nqeytoqrg = 1-4 qeynos2 Sneed\nblackburrow = 5-12 qeytoqrg,qeynos2 - - 4\n')
    two = world.World(both, dry=True)
    q = two.peoples[1]
    check([b.name for b in q.bots][:2] == ['Botcd', 'Botce'] and len(two.bots) == 24 and q.classes[2] == 'halfelf-ranger', 'peoples: their own bots (%s...)' % q.bots[0].name)
    check(q.bots[0].zone == 'qeytoqrg' and two.bots[0].zone == 'innothule', 'peoples: each starts in the first zone of its ladder')
    q.bots[0].level = 6
    check(two.step_for(q.bots[0]).zone == 'blackburrow' and two.step_for(two.bots[0]).zone == 'innothule', 'peoples: each climbs its own ladder')
    q.bots[0].level = 1
    evening = midnight + 20 * 3600
    for i in range(24):
        two.step(evening + i * 30)
    check([sum(b.proc is not None for b in p.bots) for p in two.peoples] == [16, 8], 'peoples: all of both online at 20 h')
    few = [two.wanted(midnight + 11 * 3600, p) for p in two.peoples]
    check(few == [6, 3] and two.wanted(midnight + 11 * 3600) == 9, 'peoples: at 11 h a share of each (%s)' % few)
    both['people.qeynos']['first'] = '16'
    try:
        world.World(both, dry=True)
        check(False, 'peoples: a bot of two peoples is refused')
    except SystemExit:
        check(True, 'peoples: a bot of two peoples is refused')
    # the example is what population.sh installs
    example = configparser.ConfigParser()
    example.optionxform = str
    example.read(os.path.join(os.path.dirname(os.path.abspath(__file__)), 'world.ini.example'))
    ex = world.World(example, dry=True)
    trolls, qeynos = ex.peoples
    check(len(trolls.bots) == 16 and [b.name for b in qeynos.bots][::11] == ['Botcd', 'Botco'] and len(qeynos.classes) == len(qeynos.bots),
          'example: 16 trolls, and 12 of Qeynos with a class each')
    check(all(world.route(ex.graph, s.zone, t) for p in ex.peoples for s in p.ladder for t in s.town.split(',')), 'example: every camp has a way to its town')
    check([ex.step_for(trolls.bots[0]).key for trolls.bots[0].level in (10, 11, 12)] == ['innothule', 'feerrott', 'feerrott'] and trolls.ladder[1].together == 3,
          'example: the trolls go to the Feerrott at level 11, by three')
    b = qeynos.bots[0]
    check([ex.step_for(b).key for b.level in (4, 5, 13)] == ['qeytoqrg', 'qeytoqrg.gnolls', 'qeytoqrg.gnolls'], 'example: the people of Qeynos go to the gnolls at level 5')
    # read_log: a bot that left during a trip to town is in town, with the level of its last zone-in
    with tempfile.TemporaryDirectory() as d:
        w.logs = d
        check(world.Step('feerrott', '8-14 - - -3096,-1053,-9').camp == '-3096,-1053,-9' and w.peoples[0].ladder[0].camp == '', 'ladder: a camp, or none')
        zone_in = 't=1 bot=Botaa zone=innothule action=EnterZone id=5 level=6 npcs=1\n'
        to_town = 't=2 bot=Botaa zone=grobb action=Zoned from=innothule to=grobb ms=9 pos=1,2\n'
        back = 't=3 bot=Botaa zone=innothule action=Zoned from=grobb to=innothule ms=9 pos=1,2\n'
        for text, zone, what in ((zone_in + to_town, 'grobb', 'left in town'), (zone_in + to_town + back, 'innothule', 'back from town'),
                                 (to_town + zone_in, 'innothule', 'hunting'), (zone_in + 't=2 bot=Botaa zone=- action=Zoned result=failed from=innothule to=grobb landed=\n', 'innothule', 'did not get there')):
            with open(os.path.join(d, 'Botaa.log'), 'w') as f:
                f.write(text)
            w.read_log(bot)
            check(bot.zone == zone and bot.level == 6, 'read_log: %s (%s, level %d)' % (what, bot.zone, bot.level))
        with open(os.path.join(d, 'Botaa.log'), 'a') as f:
            f.write('t=4 bot=Botaa zone=innothule action=Worn count=9 camp=1,2,3\nt=5 bot=Botaa zone=innothule action=Worn count=2 camp=1,2,3\n')
        w.read_log(bot)
        check(bot.worn == 2, 'read_log: its equipment at the last zone-in')
        with open(os.path.join(d, 'Botaa.log'), 'a') as f:
            f.write('t=6 bot=Botaa zone=innothule action=Elsewhere camp=feerrott\n')
        check(w.read_log(bot) is True, 'read_log: it woke up away from its camp')
        with open(os.path.join(d, 'Botaa.log'), 'a') as f:
            f.write('t=7 bot=Botaa zone=feerrott action=Worn count=9 camp=1,2,3\n')
        check(w.read_log(bot) is False, 'read_log: and went back')
    # send_home: the bots playing are asked to leave, and one that does not is made to
    with tempfile.TemporaryDirectory() as d:
        for name, on_term in (('polite', 'exit 0'), ('deaf', '')):
            fake = os.path.join(d, name)
            with open(fake, 'w') as f:
                f.write("#!/bin/sh\necho up\ntrap '%s' TERM\nwhile :; do sleep 0.1; done\n" % on_term)
            os.chmod(fake, 0o755)
        cfg['world']['logs'], cfg['world']['eqbot'] = d, os.path.join(d, 'polite')
        os.environ.pop('BOTD_LOGS', None)
        live = world.World(cfg)
        polite, deaf = live.bots[0], live.bots[1]
        live.start(polite, time.time())
        live.eqbot = os.path.join(d, 'deaf')
        live.start(deaf, time.time())
        time.sleep(1)
        check(polite.proc.poll() is None and deaf.proc.poll() is None, 'send_home: two bots playing')
        live.send_home(wait=2)
        check(polite.proc.poll() == 0, 'send_home: the one asked to leave left by itself (%s)' % polite.proc.poll())
        check(deaf.proc.poll() == -9, 'send_home: the one that did not was killed (%s)' % deaf.proc.poll())
        live.reap(time.time())
        stray = live.bots[2]
        live.eqbot = os.path.join(d, 'stray')
        with open(live.eqbot, 'w') as f:
            f.write('#!/bin/sh\n[ "$EQBOT_CAMP" = innothule ] && exit 3\n')
        os.chmod(live.eqbot, 0o755)
        aways = []
        for i in range(4):
            live.start(stray, 0)
            stray.proc.wait()
            live.reap(0)
            aways.append(stray.back_at)
        check(aways[:3] == [60, 60, 60] and aways[3] >= 600, 'reap: awake in another zone, back in a minute, three times at most (%s)' % aways)

    print('[ OK ] world checks' if not failures else '[FAIL] world checks')
    return 1 if failures else 0


if __name__ == '__main__':
    sys.exit(main())
