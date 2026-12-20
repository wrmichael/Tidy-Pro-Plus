#!/usr/bin/env python3
"""Patch The Shelf's prebuilt www LittleFS image for the ESP32-P4 board.

The upstream www image (from The Shelf's installer site) shrinks uploaded
photos to AVIF, which the P4 photo screen cannot decode (hardware JPEG +
PNG only) - uploaded photos showed in the web UI but never on the device
(2026-12-20: 4x IMG_*.avif in Pictures, Photo Slide found 0 files).
It also labels the board "Heltec V4". This script unpacks the image,
patches app.js/board.js/index.html, and repacks at the same 2 MB size:

  * photo shrink (upload + Shrink button) -> JPEG, 1600 px longer side
  * AVIF/WebP uploads and AVIF files already on the shelf become shrink
    candidates, so the web page can convert them to JPEG in the browser
  * board label -> Waveshare ESP32-P4 7in

usage: patch_p4_www.py IN.bin.gz OUT.bin.gz
Needs mklittlefs (env MKLITTLEFS, else the Arduino-p4 sketchbook copy).
"""
import gzip, os, shutil, subprocess, sys, tempfile

PATCHES = {
    'app.js.gz': [
        ("shrinkPhoto(file, 'avif', 2048)", "shrinkPhoto(file, 'jpeg', 1600)"),
        (r"!/\.(gif|svg|avif)$/i.test(file.name)", r"!/\.(gif|svg)$/i.test(file.name)"),
        (r"/\.(jpe?g|png|webp|heic|heif|bmp)$/i", r"/\.(jpe?g|png|webp|heic|heif|bmp|avif)$/i"),
        ("photos become AVIF, 2048 px on the longer side (iPhone HEIC photos too)",
         "photos become JPEG, 1600 px on the longer side (iPhone HEIC photos too; AVIF cannot display on the board)"),
        ("Pictures -> AVIF 2048 px", "Pictures -> JPEG 1600 px (AVIF already on the shelf converts too)"),
        ("'Photos become AVIF, 2048 px on the longer side: often 90% smaller or more, still sharp on a laptop or TV. iPhone HEIC photos too.'",
         "'Photos become JPEG, 1600 px on the longer side, so they display on the board screen. iPhone HEIC and AVIF photos too.'"),
        ("every photo is already small (AVIF, GIF or SVG)", "every photo is already small (GIF or SVG)"),
    ],
    'board.js.gz': [
        ("// The Shelf for Heltec V4 (and V3): small touches on top of The Shelf's own page.",
         "// The Shelf for Waveshare ESP32-P4 7in: small touches on top of The Shelf's own page."),
        ("p.textContent = 'running on a Heltec V4';",
         "p.textContent = 'running on a Waveshare ESP32-P4 7in';"),
        ('<span class="chip">V4</span><span><b>Heltec V4</b>',
         '<span class="chip">P4</span><span><b>Waveshare ESP32-P4 7in</b>'),
    ],
    'index.html.gz': [
        ("<title>The Shelf · Heltec V4</title>", "<title>The Shelf · ESP32-P4 7in</title>"),
        ("Shrink songs to Opus and photos to AVIF, to free up space",
         "Shrink songs to Opus and photos to JPEG, to free up space"),
        ("photos become AVIF (often 90%+ smaller). Done right here in your browser.",
         "photos become JPEG (1600 px, so they show on the board screen). Done right here in your browser."),
    ],
    'shrink/photo.js.gz': [
        ("// Photo shrinker (The Shelf): resizes in the browser and saves as AVIF (WebP if no AVIF encoder can be loaded).",
         "// Photo shrinker (The Shelf): resizes in the browser; the P4 build asks for JPEG (AVIF cannot display on the board)."),
    ],
}

def mklittlefs():
    cands = [os.environ.get('MKLITTLEFS', ''), '/tmp/mklittlefs',
             os.path.expanduser('~/Arduino-p4/hardware/espressif/esp32/tools/mklittlefs/mklittlefs')]
    for c in cands:
        if c and os.path.exists(c):
            if os.access(c, os.X_OK):
                return c
            dst = '/tmp/mklittlefs-p4www'
            shutil.copyfile(c, dst); os.chmod(dst, 0o755)
            return dst
    sys.exit('mklittlefs not found (set MKLITTLEFS)')

def main():
    src, dst = sys.argv[1], sys.argv[2]
    mk = mklittlefs()
    with tempfile.TemporaryDirectory() as td:
        img = os.path.join(td, 'www.bin')
        open(img, 'wb').write(gzip.open(src, 'rb').read())
        size = os.path.getsize(img)
        x = os.path.join(td, 'x'); os.makedirs(x)
        subprocess.run([mk, '-u', x, img], check=True, capture_output=True)
        for rel, subs in PATCHES.items():
            p = os.path.join(x, rel)
            text = gzip.open(p, 'rt', encoding='utf-8').read()
            for old, new in subs:
                if old not in text:
                    sys.exit(f'patch anchor missing in {rel}: {old[:70]!r}')
                text = text.replace(old, new)
            with open(p, 'wb') as f:
                f.write(gzip.compress(text.encode('utf-8'), 9, mtime=0))
        out = os.path.join(td, 'out.bin')
        subprocess.run([mk, '-c', x, '-b', '4096', '-p', '256', '-s', str(size), out],
                       check=True, capture_output=True)
        assert os.path.getsize(out) == size
        # verify: unpack the repacked image and check the patches landed
        y = os.path.join(td, 'y'); os.makedirs(y)
        subprocess.run([mk, '-u', y, out], check=True, capture_output=True)
        app = gzip.open(os.path.join(y, 'app.js.gz'), 'rt', encoding='utf-8').read()
        assert "shrinkPhoto(file, 'avif'" not in app and app.count("shrinkPhoto(file, 'jpeg', 1600)") == 2
        board = gzip.open(os.path.join(y, 'board.js.gz'), 'rt', encoding='utf-8').read()
        assert 'Waveshare ESP32-P4 7in' in board and 'running on a Heltec' not in board
        with open(dst, 'wb') as f:
            f.write(gzip.compress(open(out, 'rb').read(), 9, mtime=0))
    print(f'patched www -> {dst} ({size} bytes image)')

if __name__ == '__main__':
    main()
