"""Recompiler configuration for StarCraft 64 (U) (sha1 a36d91b5aac7bb95df0d7de5f9814f5270e25c2b)."""

ROM = 'orig/sc64.z64'

# main segment: (rom offset, vram, code size, code+data size)
MAIN = (0x1000, 0x80000400, 0xA1760 - 0x400, 0x800D5A40 - 0x80000400)
# overlays loaded by 8002B584(n) to 0x8011FBF0 (code+data, same VRAM): (rom, vram, size, size)
OVERLAYS = [
    (0xD6640, 0x8011FBF0, 0xD2A0, 0xD2A0),
    (0xE38E0, 0x8011FBF0, 0x49130, 0x49130),
]
SEGMENTS = [MAIN]

ENTRY = 0x80000400

# Extra function entry points (found at runtime / by hand).
EXTRA_SEEDS = [
]

# Addresses that are NOT functions even if they look like one.
OVL_SEEDS = {}

NOT_FUNCS = set([
])

# Functions implemented by the host runtime (no body generated).  addr -> C name used by the runtime.
HLE = {
    0x80091300: 'memcpy',          # hand-written bcopy-style memcpy(dst,src,n), returns dst
    0x80091400: 'memset',          # memset(dst,c,n)
    # --- libultra OS (identified by hand, see FINDINGS.md) ---
    0x80090690: 'osStartThread',
    0x800907B0: 'osAiSetFrequency',
    0x800908D0: 'osCreateThread',
    0x800909A0: 'osSetThreadPri',
    0x80090A70: 'osCreatePiManager',
    0x80090C00: 'osCreateViManager',
    0x80090F40: 'osAiSetNextBuffer',
    0x80090FE0: 'osInitialize',
    0x80097D40: 'osPiStartDma',
    0x8009CB10: 'osEPiStartDma',
    0x8009CBB0: 'osCartRomInit',
    0x80097DF0: 'osRecvMesg',
    0x8009B590: 'osSendMesg',
    0x8009E760: 'osJamMesg',
    0x800997E0: 'osSetEventMesg',
    0x80099C90: '__osDisableInt',
    0x80099D00: '__osRestoreInt',
    0x8009C8A0: 'osSetIntMask',
    0x80099700: 'osGetTime',
    0x8009B6C0: 'osGetCount',
    0x80099100: 'osViGetCurrentLine',
    0x80099790: 'osViSwapBuffer',
    0x800990C0: 'osViGetCurrentFramebuffer',
    0x80099AD0: 'osViGetNextFramebuffer',
    0x80097CE0: 'osViBlack',
    0x8009C4D0: 'osViSetMode',
    0x8009C520: 'osViSetSpecialFeatures',
    0x800974E0: 'osViSetYScale',
    0x80099890: 'osSpTaskLoad',
    0x80099A9C: 'osSpTaskStartGo',
    0x8009C690: 'osAiGetStatus',
    0x8009B6D0: '__osAiDeviceBusy',
    0x8009B6F0: 'osVirtualToPhysical',
    0x8009B820: 'osWritebackDCache',
    0x80004F30: 'osInvalDCache',
    0x80004F00: 'osWritebackDCacheAll',
    0x80004FE0: 'osInvalICache',
    0x8009CDB0: 'osStopThread',
    0x8009F100: 'osYieldThread',
    # controller (SI)
    0x8009D200: 'osContInit',
    0x8009D510: 'osContStartReadData',
    0x8009D598: 'osContGetReadData',
    0x8009D6F0: 'osContStartQuery',
    0x8009D770: 'osContGetQuery',
    0x8009CD30: 'osViSetEvent',
    # game-side FlashRAM wrappers (128 KB flash, 128-byte pages)
    0x80097A40: 'flashInit',
    0x80097A94: 'flashEraseAll',
    0x80097AC4: 'flashEraseSectors',
    0x80097B24: 'flashWrite',
    0x80097C1C: 'flashRead',
    0x8009CE70: 'osPfsUnknownCE70',
    0x8009CFB4: 'osPfsUnknownCFB4',
    # game patches (rt/game_patches.c): saving custom games
    0x8004021C: 'loadSaveMenuSetup',
    0x800899F0: 'loadSavedGame',
    0x8002F43C: 'restoreSavedState',
    0x800287FC: 'meleeSetup',
    0x800338A8: 'restoreGameState',
    0x800333B8: 'saveSlotInfo',   # rt/game_patches.c: map id -> episode/mission/race + custom details
    0x8007A670: 'talkPortrait',   # rt/game_patches.c: every voice line (unit, duration, alert, kind)
    0x8003E7A4: 'gameInitPlayers',   # rt/game_patches.c: kept custom setup after the player deal
}
