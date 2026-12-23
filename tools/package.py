#!/usr/bin/env python3
"""TidyOS Pro: turn the build outputs into the files the web flasher and the updaters use.

  firmware/pro-<b>-boot.bin        0x0 .. 0x9000   bootloader + partition table
  firmware/pro-<b>-main.bin        0xE000 ..       boot selection (blank), boot menu, TidyOS Pro
  firmware/pro-<b>-dual-main.bin   0xE000 ..       the same + The Shelf + its web app (dual boot)
  firmware/tidyos-pro-<b>.bin      TidyOS Pro, field build (the field tools + everyday apps)
  firmware/tidyos-pro-<b>-full.bin TidyOS Pro, full build (+ every TidyOS-ESP32 app: games, Doodle, Latch...)
                                   The one-click images and the Wi-Fi updater use the full build when there is one.
  manifest-pro-<b>[-dual].json     esp-web-tools manifests (the install buttons)
  manifest-pro[-r8].json           what TidyOS Pro's updater reads
  shelf/ota/shelf-<b>-dual.*       what The Shelf's own updater reads on a dual-boot board

<b> is v4 (ESP32-S3R2), v4-r8 (ESP32-S3R8), v3 (ESP32-S3FN8: 8 MB flash, no PSRAM; TidyOS Pro only,
partitions-v3.csv) or xiao (Seeed XIAO ESP32S3: ESP32-S3R8, 8 MB flash; TidyOS Pro only, partitions-xiao.csv, VGA out). The V3's install manifest is manifest-pro-v3-install.json and its updater reads
manifest-pro-v3.json. The settings area (0x9000-0xE000: Wi-Fi etc.) is
never written by an install, so reinstalling keeps them.

usage: package.py VERSION BUILD_DIR [SHELF_WWW_V4 [SHELF_WWW_R8 [SHELF_WWW_MMC]]]
  BUILD_DIR holds b-s3, b-boot, b-shelf (V4), b-s3r8, b-bootr8, b-shelfr8 (V4-R8) and b-s3v3, b-bootv3 (V3), b-s3xiao, b-bootxiao (XIAO),
  plus b-s3full / b-s3r8full (built with -DTIDY_ALL_APPS=1)
"""
import sys, os, json, gzip, hashlib, re

if len(sys.argv) < 3: sys.exit('usage: package.py VERSION BUILD_DIR [SHELF_WWW_V4 [SHELF_WWW_R8 [SHELF_WWW_MMC]]]')
# the web app images are optional (PowerShell drops "" arguments): without one, the P4 reuses its published
# P4-patched web app (shelf/ota/shelf-p4-dual-www.bin.gz)
ver, bd = sys.argv[1:3]
www_v4, www_r8, www_mmc = (sys.argv[3:6] + ['', '', ''])[:3]
root = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
fw = os.path.join(root, 'firmware'); os.makedirs(fw, exist_ok=True)
ota = os.path.join(root, 'shelf', 'ota'); os.makedirs(ota, exist_ok=True)

MENU, TIDY, SHELF, WWW, END_DUAL = 0x10000, 0x80000, 0x380000, 0x580000, 0x780000

def rd(p): return open(p, 'rb').read()
def place(img, off, data, base):
    img[off - base: off - base + len(data)] = data

def shelf_version():
    s = open(os.path.join(root, 'source', 'ShelfDual', 'ShelfV4', 'board.h')).read()
    return re.search(r'#define FW_VERSION "([^"]+)"', s).group(1)

def sync_p4_versions(tidy, shelf):
    """The flasher page names the P4's versions in a few places of plain text: keep them in step with the build."""
    p = os.path.join(root, 'index.html')
    s = open(p, encoding='utf-8', newline='').read()
    V = r'\d+\.\d+\.\d+'
    pats = [(r'(TidyOS Pro )' + V + r'( \+ The Shelf )' + V, r'\g<1>' + tidy + r'\g<2>' + shelf),
            (r'(touch &middot; )' + V + r'( / Shelf )' + V, r'\g<1>' + tidy + r'\g<2>' + shelf),
            (r'(installs <b>TidyOS Pro )' + V + r'(</b> and <b>The Shelf )' + V, r'\g<1>' + tidy + r'\g<2>' + shelf)]
    n = 0
    for a, b in pats:
        s, k = re.subn(a, b, s); n += k
    open(p, 'w', encoding='utf-8', newline='').write(s)
    print(f'index.html: {n} P4 version mentions set to {tidy} / Shelf {shelf}')

NAMES = {'v4': 'Heltec V4', 'v4-r8': 'Heltec V4-R8', 'v4-mmc': 'Heltec V4 MMC', 'v3': 'Heltec V3', 'xiao': 'Seeed XIAO ESP32S3'}
ONLY_TIDY = ('v3', 'xiao')                         # 8 MB boards: TidyOS Pro only, no Shelf
# v4-mmc: a Heltec V4 with a 4-bit SD/MMC card reader. TidyOS Pro and the boot menu are the V4's (they find the
# card on either); only The Shelf differs (its -DSHELF_MMC build, in b-shelfmmc).
for b, sfx, ssfx in (('v4', '', ''), ('v4-r8', 'r8', 'r8'), ('v4-mmc', '', 'mmc'), ('v3', 'v3', 'v3'), ('xiao', 'xiao', 'xiao')):
    s3, boot, shelf = (os.path.join(bd, 'b-s3' + sfx), os.path.join(bd, 'b-boot' + sfx), os.path.join(bd, 'b-shelf' + ssfx))
    ab = 'v4' if b == 'v4-mmc' else b               # whose TidyOS Pro files these are
    if not os.path.exists(os.path.join(s3, 'TidyOSPro.ino.bin')):
        print('skipping', b, '(not built)'); continue
    bl = rd(os.path.join(s3, 'TidyOSPro.ino.bootloader.bin'))
    pt = rd(os.path.join(s3, 'TidyOSPro.ino.partitions.bin'))
    menu = rd(os.path.join(boot, 'TidyBoot.ino.bin'))
    app = rd(os.path.join(s3, 'TidyOSPro.ino.bin'))
    open(os.path.join(fw, f'tidyos-pro-{ab}.bin'), 'wb').write(app)          # field build
    fp = os.path.join(bd, 'b-s3' + sfx + 'full', 'TidyOSPro.ino.bin')
    if os.path.exists(fp):
        app = rd(fp); open(os.path.join(fw, f'tidyos-pro-{ab}-full.bin'), 'wb').write(app)
    assert len(menu) <= TIDY - MENU, 'boot menu too big'
    slot = 0x400000 - TIDY if b == 'xiao' else SHELF - TIDY     # partitions-xiao.csv: a 3.5 MB TidyOS Pro slot
    assert len(app) <= slot, 'TidyOS Pro too big'
    bootimg = bytearray(b'\xff' * 0x9000); bootimg[0:len(bl)] = bl; bootimg[0x8000:0x8000 + len(pt)] = pt
    open(os.path.join(fw, f'pro-{b}-boot.bin'), 'wb').write(bootimg)
    main = bytearray(b'\xff' * (TIDY + len(app) - 0xE000))
    place(main, MENU, menu, 0xE000); place(main, TIDY, app, 0xE000)
    if b != 'v4-mmc': open(os.path.join(fw, f'pro-{b}-main.bin'), 'wb').write(main)
    parts = lambda m: [{'path': f'firmware/pro-{b}-boot.bin', 'offset': 0}, {'path': f'firmware/{m}', 'offset': 0xE000}]
    name = 'TidyOS Pro for ' + NAMES[b]
    json.dump({'name': name, 'version': ver, 'new_install_prompt_erase': True,
               'builds': [{'chipFamily': 'ESP32-S3', 'parts': parts(f'pro-{ab}-main.bin')}]},
              open(os.path.join(root, f'manifest-pro-{b}' + ('-install' if b in ONLY_TIDY else '') + '.json'), 'w'), indent=2)
    # TidyOS Pro's own updater (the V4 MMC reads the V4's)
    if b != 'v4-mmc': json.dump({'name': name, 'version': ver,
               'tidyos': {'version': ver, 'app': f'firmware/tidyos-pro-{b}' + ('-full' if os.path.exists(fp) else '') + '.bin', 'size': len(app), 'sha256': hashlib.sha256(app).hexdigest()}},
              open(os.path.join(root, {'v4': 'manifest-pro.json', 'v4-r8': 'manifest-pro-r8.json', 'v3': 'manifest-pro-v3.json', 'xiao': 'manifest-pro-xiao.json'}[b]), 'w'), indent=2)
    if b in ONLY_TIDY:                              # no Shelf on the V3 or the XIAO
        print(f'{b}: menu {len(menu)//1024} KB, TidyOS Pro {len(app)//1024} KB of {slot//1024} KB'); continue
    # dual boot: + The Shelf and its web app
    sp = os.path.join(shelf, 'ShelfV4.ino.bin')
    wp = {'v4': www_v4, 'v4-r8': www_r8, 'v4-mmc': www_mmc}[b]
    old = os.path.join(fw, f'pro-{b}-dual-main.bin')
    reuse = not os.path.exists(sp) and os.path.exists(old)   # The Shelf not rebuilt: take it from the image already here
    if reuse:
        o = rd(old)
        sapp = o[SHELF - 0xE000:WWW - 0xE000].rstrip(b'\xff'); sapp += b'\xff' * (-len(sapp) % 16)
        www = o[WWW - 0xE000:END_DUAL - 0xE000]
    if reuse or (os.path.exists(sp) and wp and os.path.exists(wp)):
        if not reuse: sapp = rd(sp); www = gzip.open(wp).read() if wp.endswith('.gz') else rd(wp)
        assert len(sapp) <= WWW - SHELF and len(www) <= END_DUAL - WWW
        dual = bytearray(b'\xff' * (END_DUAL - 0xE000))
        place(dual, MENU, menu, 0xE000); place(dual, TIDY, app, 0xE000); place(dual, SHELF, sapp, 0xE000); place(dual, WWW, www, 0xE000)
        open(os.path.join(fw, f'pro-{b}-dual-main.bin'), 'wb').write(dual)
        json.dump({'name': name + ' + The Shelf (dual boot)', 'version': ver, 'new_install_prompt_erase': True,
                   'builds': [{'chipFamily': 'ESP32-S3', 'parts': parts(f'pro-{b}-dual-main.bin')}]},
                  open(os.path.join(root, f'manifest-pro-{b}-dual.json'), 'w'), indent=2)
        sid = f'shelf-{b}-dual'
        if reuse: print(f'{b}: The Shelf reused from the existing dual-boot image')
        if not reuse: open(os.path.join(ota, sid + '-app.bin.gz'), 'wb').write(gzip.compress(sapp, 9, mtime=0))
        if not reuse: open(os.path.join(ota, sid + '-www.bin.gz'), 'wb').write(gzip.compress(www, 9, mtime=0))
        if not reuse: json.dump({'version': shelf_version(), 'app': sid + '-app.bin.gz', 'appSize': len(sapp), 'www': sid + '-www.bin.gz', 'wwwSize': len(www)},
                  open(os.path.join(ota, sid + '.json'), 'w'))
    print(f'{b}: menu {len(menu)//1024} KB, TidyOS Pro {len(app)//1024} KB of {(SHELF-TIDY)//1024} KB')

# ---- Waveshare ESP32-P4-WIFI6-Touch-LCD-7B (ESP32-P4, 32 MB flash, partitions-p4.csv): dual boot, or TidyOS Pro only.
# Built on arduino-esp32 core 3.x: b-p4 (TidyOS Pro, full build), b-bootp4 (its boot menu), b-shelfp4 (The Shelf,
# -DSHELF_P4). The P4's bootloader sits at 0x2000 (not 0x0), and its slots are bigger: boot menu 0x10000 (1 MB),
# TidyOS Pro 0x110000 (6 MB), The Shelf 0x710000 (3 MB), an extra slot for firmware from the card (filled by the
# boot menu, 0xA10000), the crash dump, The Shelf's web app 0xE00000 (2 MB: the V4's image), then files.
P4_MENU, P4_TIDY, P4_SHELF, P4_WWW, P4_END = 0x10000, 0x110000, 0x710000, 0xE00000, 0x1000000
P4_SHELF_SIZE = 0x300000
s3, boot, shelf = os.path.join(bd, 'b-p4'), os.path.join(bd, 'b-bootp4'), os.path.join(bd, 'b-shelfp4')
if os.path.exists(os.path.join(s3, 'TidyOSPro.ino.bin')) and os.path.exists(os.path.join(boot, 'TidyBoot.ino.bin')):
    bl = rd(os.path.join(s3, 'TidyOSPro.ino.bootloader.bin'))
    pt = rd(os.path.join(s3, 'TidyOSPro.ino.partitions.bin'))
    menu = rd(os.path.join(boot, 'TidyBoot.ino.bin'))
    app = rd(os.path.join(s3, 'TidyOSPro.ino.bin'))
    assert len(bl) <= 0x6000 and len(menu) <= P4_TIDY - P4_MENU and len(app) <= P4_SHELF - P4_TIDY, 'P4 image too big'
    open(os.path.join(fw, 'tidyos-pro-p4-full.bin'), 'wb').write(app)
    bootimg = bytearray(b'\xff' * 0x9000); bootimg[0x2000:0x2000 + len(bl)] = bl; bootimg[0x8000:0x8000 + len(pt)] = pt
    open(os.path.join(fw, 'pro-p4-boot.bin'), 'wb').write(bootimg)
    main = bytearray(b'\xff' * (P4_TIDY + len(app) - 0xE000))
    place(main, P4_MENU, menu, 0xE000); place(main, P4_TIDY, app, 0xE000)
    open(os.path.join(fw, 'pro-p4-main.bin'), 'wb').write(main)
    name = 'TidyOS Pro for Waveshare ESP32-P4-WIFI6-Touch-LCD-7B'
    p4parts = lambda m: [{'path': 'firmware/pro-p4-boot.bin', 'offset': 0}, {'path': f'firmware/{m}', 'offset': 0xE000}]
    json.dump({'name': name, 'version': ver, 'new_install_prompt_erase': True,
               'builds': [{'chipFamily': 'ESP32-P4', 'parts': p4parts('pro-p4-main.bin')}]},
              open(os.path.join(root, 'manifest-pro-p4-install.json'), 'w'), indent=2)
    json.dump({'name': name, 'version': ver,
               'tidyos': {'version': ver, 'app': 'firmware/tidyos-pro-p4-full.bin', 'size': len(app), 'sha256': hashlib.sha256(app).hexdigest()}},
              open(os.path.join(root, 'manifest-pro-p4.json'), 'w'), indent=2)
    print(f'p4: menu {len(menu)//1024} KB, TidyOS Pro {len(app)//1024} KB of {(P4_SHELF-P4_TIDY)//1024} KB')
    # dual boot: + The Shelf (its P4 build) and its web app (the V4's, taken from the V4 dual-boot image)
    # The P4's web app is the V4's patched for this board (tools/patch_p4_www.py: JPEG photos, resumable uploads,
    # video conversion, the board's name). With no image given, keep the patched one already published
    # (shelf/ota/shelf-p4-dual-www.bin.gz); only fall back to the V4's unpatched one if there is none.
    sp, v4dual = os.path.join(shelf, 'ShelfV4.ino.bin'), os.path.join(fw, 'pro-v4-dual-main.bin')
    p4www = os.path.join(ota, 'shelf-p4-dual-www.bin.gz')
    if os.path.exists(sp) and (os.path.exists(p4www) or os.path.exists(v4dual) or (www_v4 and os.path.exists(www_v4))):
        sapp = rd(sp)
        if www_v4 and os.path.exists(www_v4): www = gzip.open(www_v4).read() if www_v4.endswith('.gz') else rd(www_v4)
        elif os.path.exists(p4www): www = gzip.open(p4www).read(); print('p4: The Shelf web app reused from', os.path.relpath(p4www, root))
        else: www = rd(v4dual)[WWW - 0xE000:END_DUAL - 0xE000]; print('p4: WARNING: The Shelf web app is the V4 one, not patched for the P4 (tools/patch_p4_www.py)')
        assert len(sapp) <= P4_SHELF_SIZE and len(www) <= P4_END - P4_WWW
        dual = bytearray(b'\xff' * (P4_END - 0xE000))
        place(dual, P4_MENU, menu, 0xE000); place(dual, P4_TIDY, app, 0xE000); place(dual, P4_SHELF, sapp, 0xE000); place(dual, P4_WWW, www, 0xE000)
        # (trailing blank flash isn't sent: the image ends after The Shelf's web app's last data)
        end = len(dual.rstrip(b'\xff')); end += -end % 4096
        open(os.path.join(fw, 'pro-p4-dual-main.bin'), 'wb').write(dual[:end])
        json.dump({'name': name + ' + The Shelf (dual boot)', 'version': ver, 'new_install_prompt_erase': True,
                   'builds': [{'chipFamily': 'ESP32-P4', 'parts': p4parts('pro-p4-dual-main.bin')}]},
                  open(os.path.join(root, 'manifest-pro-p4-dual.json'), 'w'), indent=2)
        sid = 'shelf-p4-dual'                         # what The Shelf's own updater reads on this board
        open(os.path.join(ota, sid + '-app.bin.gz'), 'wb').write(gzip.compress(sapp, 9, mtime=0))
        open(os.path.join(ota, sid + '-www.bin.gz'), 'wb').write(gzip.compress(www, 9, mtime=0))
        json.dump({'version': shelf_version(), 'app': sid + '-app.bin.gz', 'appSize': len(sapp), 'www': sid + '-www.bin.gz', 'wwwSize': len(www)},
                  open(os.path.join(ota, sid + '.json'), 'w'))
        print(f'p4 dual boot: The Shelf {len(sapp)//1024} KB of {P4_SHELF_SIZE//1024} KB, web app {len(www)//1024} KB')
    sync_p4_versions(ver, shelf_version())
else:
    print('skipping p4 (not built)')
