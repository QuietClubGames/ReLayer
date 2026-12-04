"""Online play test: two copies of ReLayer on this PC, linked through a (simulated) bad connection.

Each copy presses its own random but repeatable controls (FGT_NET_TEST: a coin and Start, then random stick
and buttons). A third, ordinary run is given both players' controls, each delayed by the input delay as online
play applies them (FGT_NET_SOLO). All three must end with the same RAM fingerprint, and the two linked copies
must agree every time they compare memory on the way.

    python tools/netplay_test.py [--frames N] [--delay D] [--sim "ms,jitter,loss%"] [--sim2 ...] [--fast] [--wide]

--sim is the host's outgoing connection and --sim2 the joiner's (default: the same). --fast runs the linked
copies as fast as they can instead of at 60 frames a second (a harsher test of the waiting logic).
--wide: the host plays in widescreen (FGT_GTE_WIDE); the joiner must take it from the host to stay in step.
Each run has its own folder under build/nettest (fgtlayer.log, stdout).
"""
import argparse, os, re, subprocess, sys, time

ap = argparse.ArgumentParser()
ap.add_argument('--frames', type=int, default=6000)
ap.add_argument('--delay', type=int, default=2)
ap.add_argument('--sim', default='')
ap.add_argument('--sim2', default=None)
ap.add_argument('--port', type=int, default=7611)
ap.add_argument('--fast', action='store_true')
ap.add_argument('--exe', default=None)
ap.add_argument('--no-solo', action='store_true')
ap.add_argument('--wide', action='store_true', help='the host (and the ordinary run) in widescreen')
ap.add_argument('--out', default='nettest', help='folder under build/ for this run')
a = ap.parse_args()

root = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
exe = os.path.abspath(a.exe) if a.exe else os.path.join(root, 'build', 'pc', 'fgtlayer.exe')
out = os.path.join(root, 'build', a.out)
CLOCK = '1767225600'     # 2026-01-01 00:00: the same clock in every run

base = [exe, '--headless', '--rom', os.path.join(root, 'baserom'), '--frames', str(a.frames)]


def start(name, extra, env_extra):
    d = os.path.join(out, name)
    os.makedirs(d, exist_ok=True)
    env = dict(os.environ)
    for k in ('FGT_NET_SIM', 'FGT_NET_TEST', 'FGT_NET_SOLO', 'FGT_NET_PACE', 'FGT_GTE_WIDE'):
        env.pop(k, None)
    env['FGT_CLOCK'] = CLOCK
    env.update(env_extra)
    log = open(os.path.join(d, 'stdout.txt'), 'w')
    return subprocess.Popen(base + extra, cwd=d, stderr=subprocess.STDOUT, stdout=log, env=env), log


def result(name):
    d = os.path.join(out, name)
    text = open(os.path.join(d, 'stdout.txt'), errors='replace').read()
    try:
        logtext = open(os.path.join(d, 'fgtlayer.log'), errors='replace').read()
    except OSError:
        logtext = ''
    m = re.search(r'\[stop\] reached (\d+) frames, RAM fingerprint ([0-9A-F]+)', text)
    lines = [l for l in logtext.splitlines() if 'netplay:' in l]
    return (m.group(2) if m else None), lines, text + logtext


t0 = time.time()
procs = []
wide = {'FGT_GTE_WIDE': '3072'} if a.wide else {}
if not a.no_solo:
    procs.append(start('solo', [], dict({'FGT_NET_SOLO': str(a.delay)}, **wide)))
pace = {'FGT_NET_PACE': '0'} if a.fast else {}
sim1 = {'FGT_NET_SIM': a.sim} if a.sim else {}
sim2s = a.sim if a.sim2 is None else a.sim2
sim2 = {'FGT_NET_SIM': sim2s} if sim2s else {}
procs.append(start('host', ['--netplay-host', str(a.port), '--netplay-delay', str(a.delay)], dict(FGT_NET_TEST='0', **pace, **sim1, **wide)))
time.sleep(0.5)
procs.append(start('join', ['--netplay-join', '127.0.0.1:%d' % a.port], dict(FGT_NET_TEST='1', **pace, **sim2)))
limit = a.frames / 40.0 + 120
for p, log in procs:
    try:
        p.wait(timeout=max(5, limit - (time.time() - t0)))
    except subprocess.TimeoutExpired:
        p.kill()
    log.close()

names = ([] if a.no_solo else ['solo']) + ['host', 'join']
prints = {}
for nme in names:
    fp, lines, text = result(nme)
    prints[nme] = fp
    print('%-5s fingerprint %s' % (nme, fp))
    for l in lines:
        if 'rollbacks' in l or 'memory compared' in l or 'OUT OF STEP' in l or 'not final' in l or 'lost' in l or 'left' in l:
            print('      ' + l.split('netplay: ', 1)[-1])
    if fp is None:
        print('      (did not finish) last lines:')
        for l in text.splitlines()[-4:]:
            print('      | ' + l)
# The two linked copies stop at the same frame, and whichever closes first says goodbye. If the other is then
# still settling that very last frame, it reports that the other player left, in place of a fingerprint. That
# is the test ending, not the game going wrong: such a copy is not counted (its memory checks still are).
for nme in ('host', 'join'):
    ended = ''.join(l for l in result(nme)[1] if 'lost' in l or 'left the game' in l)
    if prints[nme] is None and any('(frame %d)' % f in ended for f in (a.frames - 1, a.frames)):
        print('%-5s closed second, on the last frame: not counted' % nme)
        del prints[nme]
ok = len(prints) >= 2 and len(set(prints.values())) == 1 and None not in prints.values()
bad_checks = any('OUT OF STEP' in result(nme)[2] for nme in ('host', 'join'))
checks = sum(int(m) for nme in ('host', 'join') for m in re.findall(r'compared with the other player (\d+) times', result(nme)[2]))
print('RESULT: %s  (%.0f s; frames %d, delay %d, sim "%s" / "%s"%s; %d memory comparisons)' % (
    'PASS' if ok and not bad_checks else 'FAIL', time.time() - t0, a.frames, a.delay, a.sim, sim2s,
    ', fast' if a.fast else '', checks))
sys.exit(0 if ok and not bad_checks else 1)
