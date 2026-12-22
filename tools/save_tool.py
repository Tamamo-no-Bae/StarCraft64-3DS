"""StarCraft 64 FlashRAM save (128 KB) helper.
Block at 0xC000 (copy at 0x1C000): u32 Adler-32 (seed 0xCAFEBABE) of the next 252 bytes, then settings/progress
(52 bytes copied to 800D13C4 by 8002F8A8).
Bytes 4..9 of the block = mission progress of Episodes I..VI (IV..VI = Brood War, needs the Expansion Pak mode).
usage: save_tool.py show FILE | save_tool.py unlock FILE | save_tool.py set FILE OFFSET VALUE [...]
  (OFFSET = byte in the block, 4..255).  unlock = all missions of all six episodes (keeps a FILE.bak copy).
  The save must exist: start the game once and go to the main menu first."""
import sys, struct

def adler(seed, data):
    a, b = seed & 0xFFFF, seed >> 16
    for c in data:
        a = (a + c) % 65521; b = (b + a) % 65521
    return (b << 16) | a

def check(d, base):
    return struct.unpack_from('>I', d, base)[0] == adler(0xCAFEBABE, d[base + 4:base + 256])

def main():
    cmd, f = sys.argv[1], sys.argv[2]
    d = bytearray(open(f, 'rb').read())
    if cmd == 'show':
        for base in (0xC000, 0x1C000):
            print(hex(base), 'checksum ok' if check(d, base) else 'BAD', d[base:base + 56].hex())
    elif cmd in ('set', 'unlock'):
        args = sys.argv[3:] if cmd == 'set' else [str(o) for e in range(6) for o in (4 + e, 16)]
        if cmd == 'unlock':
            if not (check(d, 0xC000) or check(d, 0x1C000)):
                raise SystemExit('no valid save block in %s (start the game once first)' % f)
            open(f + '.bak', 'wb').write(d)
        for base in (0xC000, 0x1C000):
            for i in range(0, len(args), 2):
                d[base + int(args[i], 0)] = int(args[i + 1], 0)
            struct.pack_into('>I', d, base, adler(0xCAFEBABE, d[base + 4:base + 256]))
        open(f, 'wb').write(d)
        print('written', f)

if __name__ == '__main__':
    main()
