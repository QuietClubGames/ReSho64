"""Write an input script that starts a game and then presses random stick directions and buttons.

  mashscript.py <out.txt> [--two] [--rasetsu] [--seed N] [--until FRAME]

One player by default: coin, Start, A on the fighter (frame 2070), A on the version screen (2300), A to
skip what follows, then random presses from frame 2900. --rasetsu moves right on the version screen
first. --two adds a second player who joins straight away and does the same (a versus game).
For forcing fighters with tools/pokeshot.py and checking that they hold up.
"""
import random, sys

args = sys.argv[1:]
out = args[0]
two = '--two' in args
rasetsu = '--rasetsu' in args
seed = int(args[args.index('--seed') + 1]) if '--seed' in args else 7
until = int(args[args.index('--until') + 1]) if '--until' in args else 9000
rng = random.Random(seed)
players = ['p1', 'p2'] if two else ['p1']
ev = {}


def hold(frame, names, length=6):
    ev.setdefault(frame, set()).update(names)
    ev.setdefault(frame + length, set())


hold(1800, ['coin1'])
if two:
    hold(1820, ['coin2'])
hold(1900, ['p1start'])
if two:
    hold(1930, ['p2start'])
for f in (2070, 2300, 2500, 2700):
    hold(f, [p + 'b1' for p in players])
if rasetsu:
    hold(2250, [p + 'right' for p in players])
steps = []
for f in sorted(ev):
    steps.append((f, sorted(ev[f])))
f = 2900
while f < until:
    held = []
    for p in players:
        if rng.random() < 0.6:
            held.append(p + rng.choice(['left', 'right', 'right', 'down', 'up']))
        if rng.random() < 0.8:
            held.append(p + rng.choice(['b1', 'b2', 'b3', 'b1', 'b2']))
    steps.append((f, held))
    f += rng.randint(4, 14)
open(out, 'w').write(';'.join('%d=%s' % (f, ','.join(h)) for f, h in steps))
print(out, len(steps), 'steps')
