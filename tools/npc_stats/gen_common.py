"""What the generators of the loot patches share: reading a table, writing long lists of values."""
import subprocess


def rows(sql, db='eqclassic'):
    out = subprocess.run(['mysql', '--skip-ssl', '-ueqc', '-peqc', '-N', '--default-character-set=utf8mb4', db, '-e', sql],
                         capture_output=True, check=True).stdout.decode('utf8', 'replace')
    return [line.split('\t') for line in out.split('\n') if line]


def lines(values, width=150):
    out, line = [], ' '
    for n, v in enumerate(values):
        t = ' %s%s' % (v, ',' if n < len(values) - 1 else '')
        if len(line) + len(t) > width:
            out.append(line)
            line = ' '
        line += t
    return '\n'.join(out + [line])


def quote(s):
    return "'" + s.replace("\\", "\\\\").replace("'", "''") + "'"
