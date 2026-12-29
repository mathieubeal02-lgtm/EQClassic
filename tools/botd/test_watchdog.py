#!/usr/bin/env python3
"""Checks watchdog.py without servers: a zone that goes away is started again, at the right moment and not for ever.
Exit 1 on failure."""
import os
import sys
import tempfile

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import watchdog  # noqa: E402

failures = 0


def check(ok, what):
    global failures
    print('[ OK ]' if ok else '[FAIL]', what)
    failures += 0 if ok else 1


class Servers:
    """The processes as watchdog.py sees them, and a run-wine.sh that writes down what it was asked."""

    def __init__(self, folder):
        self.folder = folder
        self.running = {100 + i: str(7000 + i) for i in range(3)}
        self.world = True
        os.mkdir(os.path.join(folder, 'logs'))
        with open(os.path.join(folder, 'run-wine.sh'), 'w') as f:
            f.write('#!/bin/bash\necho "$@" >> asked\n')
        os.chmod(os.path.join(folder, 'run-wine.sh'), 0o755)
        watchdog.zones = lambda: dict(self.running)
        watchdog.world_runs = lambda: self.world
        watchdog.cpu = lambda pid: 0

    def asked(self):
        try:
            return open(os.path.join(self.folder, 'asked')).read().split('\n')[:-1]
        except OSError:
            return []

    def crash(self, port):
        self.running = {p: q for p, q in self.running.items() if q != port}

    def back(self, port):
        self.running[max(self.running) + 1] = port


def dog(folder, restart=True):
    return watchdog.Watchdog(os.path.join(folder, 'watchdog.log'), folder, restart)


def said(folder):
    return open(os.path.join(folder, 'watchdog.log')).read()


def main():
    with tempfile.TemporaryDirectory() as t:
        s = Servers(t)
        w = dog(t)
        w.tick()
        check(s.asked() == [], 'nothing to do while the zones run')
        s.crash('7001')
        w.tick()
        check(s.asked() == [] and 'kind=zone_gone' in said(t), 'gone: reported, and one pass left for the backtrace')
        w.tick()
        check(s.asked() == ['zone 7001'] and 'kind=zone_restarted' in said(t), 'started again at the next pass, that one only')
        s.back('7001')
        w.tick()
        w.tick()
        check(s.asked() == ['zone 7001'], 'started once')
        for _ in range(4):
            s.crash('7001')
            w.tick()
            w.tick()
            s.back('7001')
            w.tick()
        check(s.asked() == ['zone 7001'] * 3 and 'kind=zone_given_up' in said(t), 'three times an hour, then it is left down')
        s.crash('7002')
        w.tick()
        w.tick()
        check(s.asked()[-1] == 'zone 7002', 'the other zones keep their own count')
    with tempfile.TemporaryDirectory() as t:
        s = Servers(t)
        w = dog(t)
        s.running, s.world = {}, False
        for _ in range(4):
            w.tick()
        check(s.asked() == [], 'servers stopped by hand stay stopped')
        s.world = True
        w.tick()
        check(s.asked() == [], 'and world coming back alone starts no zone')
    with tempfile.TemporaryDirectory() as t:
        s = Servers(t)
        w = dog(t, restart=False)
        s.crash('7000')
        for _ in range(3):
            w.tick()
        check(s.asked() == [] and 'kind=zone_gone' in said(t), 'without --restart it only reports')
    sys.exit(1 if failures else 0)


if __name__ == '__main__':
    main()
