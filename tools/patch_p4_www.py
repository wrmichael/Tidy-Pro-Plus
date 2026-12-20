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
        ("async function uploadFiles(fileList, category) {", "// Resumable chunked upload: 256 KB chunks, each retried with backoff, resyncing\n// from the board's .part size after a drop (a lost response is safe: rewriting\n// a chunk at its offset is idempotent). Re-sending a file resumes it.\nasync function uploadChunked(file, category, relpath, onPct) {\n  const CH = 256 * 1024;\n  const qs = 'category=' + encodeURIComponent(category) + '&name=' + encodeURIComponent(file.name) +\n             '&relpath=' + encodeURIComponent(relpath || '') + '&total=' + file.size;\n  let offset = 0;\n  const status = async () => {\n    const st = await (await fetch('/api/upload-status?' + qs)).json();\n    if (st.done) return st;\n    offset = Math.min(st.have || 0, file.size);\n    return null;\n  };\n  try { const d = await status(); if (d) return d; } catch (e) { /* board may be busy: chunk retry handles it */ }\n  let fails = 0;\n  while (offset < file.size) {\n    const end = Math.min(file.size, offset + CH);\n    try {\n      const ctl = new AbortController();\n      const to = setTimeout(() => ctl.abort(), 60000);\n      const res = await fetch('/api/upload-chunk?' + qs + '&offset=' + offset,\n                              { method: 'POST', body: file.slice(offset, end), signal: ctl.signal });\n      clearTimeout(to);\n      const j = await res.json().catch(() => ({}));\n      if (res.status === 409) { offset = Math.min(j.have || 0, file.size); continue; }\n      if (!res.ok) throw new Error(j.error || ('HTTP ' + res.status));\n      if (j.done) return j;\n      offset = Math.max(end, Math.min(j.have || end, file.size));\n      fails = 0;\n      if (onPct) onPct(Math.round(100 * offset / file.size));\n    } catch (e) {\n      if (++fails > 8) throw e;\n      if (onPct) onPct(Math.round(100 * offset / file.size), true);\n      await new Promise(r => setTimeout(r, Math.min(15000, 1000 * Math.pow(2, fails))));\n      try { const d = await status(); if (d) return d; } catch (_) { /* keep retrying the chunk */ }\n    }\n  }\n  return { done: true };\n}\n\nasync function uploadFiles(fileList, category) {"),
        ("""    const form = new FormData();
    form.append('category', category);
    form.append('files', send);

    try {
      const res = await fetch('/api/upload', { method: 'POST', body: form });
      const data = await res.json();
      if (res.ok) {""",
         """    try {
      const data = send.size
        ? await uploadChunked(send, category, '', (p, retry) => { st.textContent = (retry ? 'connection dropped, retrying ' : 'uploading ') + p + '%\u2026'; })
        : await (async () => { const form = new FormData(); form.append('category', category); form.append('files', send);
            const res = await fetch('/api/upload', { method: 'POST', body: form }); return res.json(); })();
      if (data) {"""),
        ("""      const form = new FormData(); form.append('category', cat); form.append('files', out);
      const res = await fetch('/api/upload', { method: 'POST', body: form });
      const data = await res.json().catch(() => ({}));
      if (!res.ok) throw new Error(data.error || 'could not save');""",
         """      await uploadChunked(out, cat, '', p => { st.textContent = 'saving ' + p + '%\u2026'; });"""),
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
