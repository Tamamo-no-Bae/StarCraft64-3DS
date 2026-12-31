"""Self-terminating Azahar test run of the 3DS build (own Azahar copy, old-3DS mode).

usage: python tools/run_emu.py OUTDIR [timeout_sec] [shots] [quit_frame]
  shots: comma list of retrace numbers to screenshot (sdmc:/3ds/sc64/shots.txt)
- stages port3ds/sc64.3dsx and a hardlink of orig/sc64.z64 into the emulated SD card
- ends when log.txt contains 'done' or 'FATAL', or on timeout; kills only this project's Azahar
- copies log.txt and shots (as png) to OUTDIR
Never run this while the user plays in this Azahar copy (it kills it).
"""
import os, shutil, subprocess, sys, time

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
AZ = os.path.join(ROOT, 'tools', 'azahar', 'azahar-windows-msvc-2127.1.1')
EXE = os.path.join(AZ, 'azahar.exe')
SD = os.path.join(AZ, 'user', 'sdmc', '3ds', 'sc64')


def own_pids():
    ps = ("Get-CimInstance Win32_Process -Filter \"Name='azahar.exe'\" | "
          "ForEach-Object { \"$($_.ProcessId)|$($_.ExecutablePath)\" }")
    r = subprocess.run(['powershell', '-NoProfile', '-Command', ps], capture_output=True, text=True)
    mine = os.path.normcase(os.path.abspath(EXE))
    return [int(p) for p, _, path in (l.strip().partition('|') for l in r.stdout.splitlines())
            if p.isdigit() and path and os.path.normcase(os.path.abspath(path)) == mine]


def kill():
    for pid in own_pids():
        subprocess.run(['taskkill', '/F', '/PID', str(pid)], capture_output=True)
    for _ in range(20):
        if not own_pids(): return
        time.sleep(0.5)


def main():
    out = sys.argv[1]
    timeout = int(sys.argv[2]) if len(sys.argv) > 2 else 120
    shots = sys.argv[3] if len(sys.argv) > 3 else ''
    quit_frame = sys.argv[4] if len(sys.argv) > 4 else ''
    inp = sys.argv[5] if len(sys.argv) > 5 else ''
    os.makedirs(out, exist_ok=True)
    os.makedirs(SD, exist_ok=True)
    rom = os.path.join(SD, 'sc64.z64')
    if not os.path.exists(rom):
        os.link(os.path.join(ROOT, 'orig', 'sc64.z64'), rom)
    hud = os.path.join(ROOT, 'run', 'hud.dat')
    if os.path.exists(hud): shutil.copy(hud, os.path.join(SD, 'hud.dat'))
    brief = os.path.join(ROOT, 'run', 'brief.dat')
    if os.path.exists(brief): shutil.copy(brief, os.path.join(SD, 'brief.dat'))
    open(os.path.join(SD, 'debug.txt'), 'w').write('1\n')
    with open(os.path.join(SD, 'shots.txt'), 'w') as f:
        for s in shots.split(','):
            if s: f.write(s + '\n')
        if quit_frame: f.write('quit %s\n' % quit_frame)
    ip = os.path.join(SD, 'input.txt')
    if inp: shutil.copy(inp, ip)
    elif os.path.exists(ip): os.remove(ip)
    shd = os.path.join(SD, 'shots')
    if os.path.isdir(shd):
        for fn in os.listdir(shd): os.remove(os.path.join(shd, fn))
    log = os.path.join(SD, 'log.txt')
    if os.path.exists(log): os.remove(log)
    kill()
    p = subprocess.Popen([EXE, os.path.join(ROOT, 'port3ds', 'sc64.3dsx')], cwd=AZ)
    t0 = time.time(); reason = 'timeout'
    while time.time() - t0 < timeout:
        time.sleep(2)
        if p.poll() is not None: reason = 'emulator exited'; break
        if os.path.exists(log):
            txt = open(log, errors='replace').read()
            if 'FATAL' in txt or '] done' in txt: reason = 'log end'; break
    time.sleep(1)
    kill()
    # Azahar can come back to its game list (new process) when the app exits: make sure no window stays open
    for _ in range(3):
        time.sleep(2)
        kill()
    if os.path.exists(log): shutil.copy(log, os.path.join(out, 'log.txt'))
    if os.path.isdir(shd):
        from PIL import Image
        for fn in os.listdir(shd):
            Image.open(os.path.join(shd, fn)).save(os.path.join(out, fn.replace('.bmp', '.png')))
    print('run ended:', reason, 'after %.0f s' % (time.time() - t0))


if __name__ == '__main__':
    main()
