"""Build the release zips: release/SC64_3DS_<date>.zip and release/SC64_3DS_<date>_source.zip

Player zip: sc64.3dsx, README.txt, tools/ (make_hud.py, make_brief.py, save_tool.py, mpq.py).
No game data: no ROM, no hud.dat / portrait.dat / brief.dat (made by the player from their own StarCraft PC files).
Source zip: rt/, port3ds/ (Makefile, icon), tools/*.py; never gen/ (translated from the ROM) or orig/.

usage: python tools/make_release.py [date]
A dated zip is never rewritten: an existing one stops the script (use a new date / suffix).
"""
import datetime
import glob
import os
import subprocess
import sys
import zipfile

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
PLAYER_TOOLS = ['make_all.py', 'make_hud.py', 'make_portraits.py', 'make_brief.py', 'save_tool.py', 'pcdata.py', 'casc.py', 'mpq.py']


def main():
    date = sys.argv[1] if len(sys.argv) > 1 else datetime.date.today().isoformat()
    out = os.path.join(ROOT, 'release')
    os.makedirs(out, exist_ok=True)
    zplay = os.path.join(out, f'SC64_3DS_{date}.zip')
    zsrc = os.path.join(out, f'SC64_3DS_{date}_source.zip')
    for z in (zplay, zsrc):
        if os.path.exists(z):
            raise SystemExit(f'{z} exists: released zips are not rewritten')
    subprocess.run(['sh', 'tools/build_3ds.sh'], cwd=ROOT, check=True)
    tdsx = os.path.join(ROOT, 'port3ds', 'sc64.3dsx')

    def readme(name):
        return open(os.path.join(ROOT, 'port3ds', name), encoding='utf-8').read().replace('@DATE@', date).replace('\n', '\r\n')

    with zipfile.ZipFile(zplay, 'w', zipfile.ZIP_DEFLATED) as z:
        z.write(tdsx, 'sc64.3dsx')
        z.writestr('README.txt', readme('README.txt'))
        for t in PLAYER_TOOLS:
            z.write(os.path.join(ROOT, 'tools', t), 'tools/' + t)

    src = []
    src += sorted(glob.glob(os.path.join(ROOT, 'rt', '*.[ch]')))
    src += [os.path.join(ROOT, 'port3ds', f) for f in ('Makefile', 'icon.png')]
    src += sorted(f for f in glob.glob(os.path.join(ROOT, 'tools', '*.py')))
    src += [os.path.join(ROOT, 'tools', f) for f in ('build_3ds.sh', 'build_pc.sh', 'dkp.sh')]
    with zipfile.ZipFile(zsrc, 'w', zipfile.ZIP_DEFLATED) as z:
        for f in src:
            z.write(f, os.path.relpath(f, ROOT).replace('\\', '/'))
        z.writestr('README.txt', readme('README.txt'))
        z.writestr('README_SOURCE.txt', readme('README_SOURCE.txt'))

    for zp in (zplay, zsrc):
        with zipfile.ZipFile(zp) as z:
            print(zp, os.path.getsize(zp))
            for i in z.infolist():
                print(f'  {i.filename:32s} {i.file_size:9d}')


if __name__ == '__main__':
    main()
