#!/usr/bin/env python3
# CI only: run the FPU corpus guest repeatedly under gdb and report host crashes.
import subprocess, sys, tempfile, pathlib, collections
emu, rom, jit, runs = str(pathlib.Path(sys.argv[1]).resolve()), str(pathlib.Path(sys.argv[2]).resolve()), sys.argv[3], int(sys.argv[4])
here = pathlib.Path(__file__).resolve().parents[2]
body = bytes.fromhex((here / 'tests/arm-fpu/fixtures/FPU.hex').read_text())
stats = collections.Counter()
for i in range(runs):
    with tempfile.TemporaryDirectory() as t:
        w = pathlib.Path(t); (w / 'CHECK.PRG').write_bytes(body)
        (w / 'config').write_text(
            f'[GLOBAL]\nFastRAM = 64\nEmuTOS = {rom}\nBootstrap = {w}/CHECK.PRG\nTOS =\nFloppy =\n'
            f'[JIT]\nJIT = {jit}\nJITSafe = Yes\nJITFPU = No\nJITCacheSize = 8192\nJITInline = No\nJITLazyFlush = 0\n'
            '[ETH0]\nType = none\n[STARTUP]\nGrabMouse = No\n[AUDIO]\nEnabled = No\n')
        env = {'PATH': '/usr/bin:/bin', 'SDL_VIDEODRIVER': 'dummy', 'SDL_AUDIODRIVER': 'dummy', 'HOME': t}
        cmd = ['gdb', '-q', '-batch', '-ex', 'handle SIGUSR1 SIGUSR2 SIGPIPE nostop noprint', '-ex', 'run',
               '-ex', 'thread apply all bt 25', '-ex', 'info registers', '--args', emu, '-c', str(w / 'config')]
        try:
            r = subprocess.run(cmd, cwd=w, env=env, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=240)
            out = r.stdout.decode(errors='replace')
        except subprocess.TimeoutExpired as e:
            out = (e.stdout or b'').decode(errors='replace') + '\nTIMEOUT'
        if 'ARM FPU JIT GUEST PASS' in out and 'received signal' not in out:
            stats['pass'] += 1
        else:
            kind = 'signal' if 'received signal' in out else ('timeout' if 'TIMEOUT' in out else 'other')
            stats[kind] += 1
            print(f'===== run {i}: {kind}\n{out[-12000:]}', flush=True)
print(emu, 'JIT', jit, dict(stats), flush=True)
sys.exit(1 if set(stats) - {'pass'} else 0)
