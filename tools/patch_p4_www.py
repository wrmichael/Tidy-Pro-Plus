#!/usr/bin/env python3
"""Patch The Shelf's prebuilt www LittleFS image for the ESP32-P4 board.

The upstream www image (from The Shelf's installer site) shrinks uploaded
photos to AVIF, which the P4 photo screen cannot decode (hardware JPEG +
PNG only) - uploaded photos showed in the web UI but never on the device
(2026-12-20: 4x IMG_*.avif in Pictures, Photo Slide found 0 files).
It also labels the board "Heltec V4". This script unpacks the image,
patches app.js/board.js/index.html, and repacks at the same 2 MB size:

  * photo shrink (upload + Shrink button) -> JPEG fit within the board's
    1024x600 screen (never upscale, quality 0.85; PNG kept if it encodes
    smaller). eQSL-shelf conversion stays 1600 px longer side: cards must
    stay readable, they are not shrunk to screen size
  * AVIF/WebP uploads and AVIF files already on the shelf become shrink
    candidates, so the web page can convert them to JPEG in the browser.
    Existing unsupported photos (AVIF/WebP/HEIC/HEIF/GIF - e.g. eQSL cards
    shrunk to AVIF by the old www, on the eQSL shelf) convert IN PLACE via
    Pictures/eQSL -> Shrink: JPEG saved beside the original (same folder),
    original removed after the save, even when the JPEG is larger than
    the AVIF (the old size check refused exactly those conversions)
  * board label -> Waveshare ESP32-P4 7in
  * MOV/MP4 uploads to Videos convert in the browser to MJPEG (10 fps,
    max 854x480) + mono WAV sidecar: the P4 has no H.264/HEVC decoder
    (hardware H.264 is encode-only), so iPhone video cannot play as-is.
    Capture is by playback, not seeking: iOS Safari never fires 'seeked'
    for a blob-URL video (2026-12-20 timeout), so the video plays muted
    in a small in-page preview and frames are grabbed off the media clock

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
        ("shrinkPhoto(file, 'avif', 2048)", "shrinkPhoto(file, 'jpeg', 1024, 600)"),
        (r"!/\.(gif|svg|avif)$/i.test(file.name)", r"!/\.(gif|svg)$/i.test(file.name)"),
        (r"/\.(jpe?g|png|webp|heic|heif|bmp)$/i", r"/\.(jpe?g|png|webp|heic|heif|bmp|avif)$/i"),
        ("photos become AVIF, 2048 px on the longer side (iPhone HEIC photos too)",
         "photos become JPEG fit to the board screen, 1024x600 (iPhone HEIC photos too; AVIF cannot display on the board)"),
        ("Pictures -> AVIF 2048 px", "Pictures -> JPEG fit 1024x600 (AVIF already on the shelf converts too)"),
        ("'Photos become AVIF, 2048 px on the longer side: often 90% smaller or more, still sharp on a laptop or TV. iPhone HEIC photos too.'",
         "'Photos become JPEG fit within the board screen (1024x600, never enlarged), so they display fast on the board. iPhone HEIC and AVIF photos too.'"),
        ("every photo is already small (AVIF, GIF or SVG)", "every photo is already small (GIF or SVG)"),
        # MOV/MP4 -> MJPEG+WAV conversion on upload (board cannot decode
        # H.264/HEVC; see convertVideoForBoard). Anchors below match the
        # app.js text after the patches above have been applied.
        ('async function uploadFiles(fileList, category) {', '// Convert a phone MOV/MP4 (H.264 or HEVC) to board-playable MJPEG + WAV\n// sidecar, in this browser. The ESP32-P4 has a hardware H.264 *encoder*\n// only; its decoder is software and there is no HEVC at all, so the board\n// cannot play iPhone video. The browser can (Safari decodes HEVC; Chrome\n// may not), so conversion happens here on upload, like photo shrink.\n// Output: concatenated JPEG frames at 15 fps, scaled to fit the board\'s\n// 1024x600 screen (never upscaled; .15fps. in the name tells the board\n// the frame rate, older 10 fps files keep playing at 10), plus mono 22050 Hz WAV audio.\n// Audio is captured *while the video plays* through WebAudio\n// (createMediaElementSource -> ScriptProcessor, downsampled to 22050 Hz\n// mono Int16 in chunks): decodeAudioData() on the whole MOV file fails\n// on iPhone Safari (it cannot parse the MOV/HEVC container), which left\n// converted videos silent ("no audio decoded"). Fallbacks, in order:\n// captureStream + MediaRecorder during playback, then decodeAudioData\n// on the file (works for some MP4s in Chrome). Clips over 10 min refused.\nasync function convertVideoForBoard(file, onPct) {\n  const base = file.name.replace(/\\.[^.]*$/, \'\');\n  const url = URL.createObjectURL(file);\n  const v = document.createElement(\'video\');\n  v.playsInline = true; v.preload = \'auto\';\n  v.setAttribute(\'playsinline\', \'\'); v.setAttribute(\'webkit-playsinline\', \'\');\n  // Not muted: a muted element feeds silence to WebAudio. Audible output\n  // is silenced at the gain node instead (see capture setup below); if\n  // the browser refuses unmuted playback we retry muted and fall back.\n  v.muted = false; v.volume = 1;\n  // iOS Safari will not decode/seek a detached video: keep a small\n  // live preview in the page while converting (also shows progress).\n  v.style.cssText = \'position:fixed;right:8px;bottom:8px;width:160px;z-index:9999;background:#000;border-radius:8px\';\n  document.body.appendChild(v);\n  v.src = url;\n  const waitEvent = (el, name, ms) => new Promise((res, rej) => {\n    const to = setTimeout(() => rej(new Error(\'timeout waiting for \' + name)), ms);\n    el.addEventListener(name, () => { clearTimeout(to); res(); }, { once: true });\n    el.addEventListener(\'error\', () => { clearTimeout(to); rej(new Error(\'browser cannot decode this video\')); }, { once: true });\n  });\n  let audioCtx = null, audioChunks = [], audioRate = 22050, audioHow = \'\', recorder = null, recParts = [];\n  const setupAudioCapture = async () => {\n    const AC = window.AudioContext || window.webkitAudioContext;\n    if (AC) {\n      try {\n        audioCtx = new AC();\n        if (audioCtx.state === \'suspended\') await audioCtx.resume();\n        const srcNode = audioCtx.createMediaElementSource(v);\n        const gain = audioCtx.createGain(); gain.gain.value = 0;\n        const proc = audioCtx.createScriptProcessor(4096, 2, 1);\n        const inRate = audioCtx.sampleRate, ratio = inRate / audioRate;\n        let carry = 0, acc = 0, accN = 0;\n        proc.onaudioprocess = (e) => {\n          const L = e.inputBuffer.getChannelData(0);\n          const R = e.inputBuffer.numberOfChannels > 1 ? e.inputBuffer.getChannelData(1) : L;\n          const out = [];\n          for (let i = 0; i < L.length; i++) {\n            acc += (L[i] + R[i]) * 0.5; accN++; carry += 1;\n            if (carry >= ratio) {\n              const s = Math.max(-1, Math.min(1, acc / accN));\n              out.push(s < 0 ? s * 0x8000 : s * 0x7FFF);\n              carry -= ratio; acc = 0; accN = 0;\n            }\n          }\n          if (out.length) audioChunks.push(new Int16Array(out));\n        };\n        srcNode.connect(proc); proc.connect(gain); gain.connect(audioCtx.destination);\n        audioHow = \'WebAudio capture\';\n        return;\n      } catch (e) { audioCtx = null; audioChunks = []; }\n    }\n    // Fallback: captureStream + MediaRecorder (Chrome/desktop Safari).\n    try {\n      const stream = v.captureStream ? v.captureStream() : (v.mozCaptureStream && v.mozCaptureStream());\n      if (stream && window.MediaRecorder) {\n        const tracks = stream.getAudioTracks();\n        if (tracks.length) {\n          recorder = new MediaRecorder(new MediaStream(tracks));\n          recorder.ondataavailable = (e) => { if (e.data && e.data.size) recParts.push(e.data); };\n          recorder.start(1000);\n          audioHow = \'MediaRecorder capture\';\n        }\n      }\n    } catch (e) { recorder = null; }\n  };\n  try {\n    await waitEvent(v, \'loadedmetadata\', 20000);\n    if (!v.videoWidth || !isFinite(v.duration) || v.duration <= 0)\n      throw new Error(\'browser cannot decode this video\');\n    if (v.duration > 600) throw new Error(\'video over 10 minutes\');\n    const scale = Math.min(1008 / v.videoWidth, 584 / v.videoHeight, 1);\n    const w = Math.max(16, Math.round(v.videoWidth * scale / 16) * 16);\n    const h = Math.max(16, Math.round(v.videoHeight * scale / 16) * 16);\n    const canvas = document.createElement(\'canvas\'); canvas.width = w; canvas.height = h;\n    const ctx = canvas.getContext(\'2d\');\n    const fps = 15, frames = Math.max(1, Math.floor(v.duration * fps));\n    const parts = []; let lastBlob = null;\n    await setupAudioCapture();\n    // Capture while it plays, not by seeking: iPhone Safari never fires\n    // \'seeked\' for a blob-URL video. Conversion takes about as long as\n    // the clip; frames are stamped by media time and padded with\n    // duplicates if JPEG encoding falls behind.\n    try { await v.play(); }\n    catch (e) {\n      v.muted = true;\n      try { await v.play(); } catch (e2) { throw new Error(\'browser would not play the video for conversion\'); }\n    }\n    let lastT = -1, lastAdvance = Date.now();\n    while (parts.length < frames) {\n      const t = Math.min(v.currentTime, v.duration);\n      if (t > lastT + 0.001) { lastT = t; lastAdvance = Date.now(); }\n      const due = Math.min(frames - 1, Math.floor(t * fps));\n      if (due >= parts.length && v.readyState >= 2) {\n        ctx.drawImage(v, 0, 0, w, h);\n        const blob = await new Promise(r => canvas.toBlob(r, \'image/jpeg\', 0.72));\n        if (!blob) throw new Error(\'JPEG encode failed\');\n        while (parts.length < due) parts.push(lastBlob || blob);\n        parts.push(blob); lastBlob = blob;\n        if (onPct) onPct(Math.round(100 * parts.length / frames));\n        continue;\n      }\n      if (v.ended) break;\n      if (v.paused) { try { await v.play(); } catch (e) { /* watchdog below */ } }\n      if (Date.now() - lastAdvance > 12000)\n        throw new Error(\'video playback stalled in this browser\');\n      await new Promise(r => setTimeout(r, 25));\n    }\n    while (parts.length < frames && lastBlob) parts.push(lastBlob);\n    if (!parts.length) throw new Error(\'browser cannot decode this video\');\n    // Let the audio tail flush, then stop capture.\n    await new Promise(r => setTimeout(r, 350));\n    v.pause();\n    if (recorder && recorder.state !== \'inactive\') {\n      await new Promise(res => { recorder.onstop = res; try { recorder.stop(); } catch (e) { res(); } });\n    }\n    if (audioCtx) { try { await audioCtx.close(); } catch (e) {} audioCtx = null; }\n    const video = new File(parts, base + \'.15fps.mjpeg\', { type: \'video/x-motion-jpeg\' });\n    let audio = null, audioNote = \'\';\n    const totalSamples = audioChunks.reduce((a, c) => a + c.length, 0);\n    const peak = audioChunks.reduce((a, c) => { for (let i = 0; i < c.length; i += 97) a = Math.max(a, Math.abs(c[i])); return a; }, 0);\n    if (totalSamples > audioRate / 4 && peak > 30) {\n      audio = wavFileFromInt16(audioChunks, audioRate, base + \'.15fps\');\n      audioNote = \'audio via \' + audioHow;\n    } else if (recParts.length) {\n      try {\n        audio = await decodeToWav(new Blob(recParts), base + \'.15fps\');\n        if (audio) audioNote = \'audio via \' + audioHow;\n      } catch (e) { audio = null; }\n    }\n    if (!audio) {\n      // Last resort: decodeAudioData on the container (some MP4s).\n      try {\n        audio = await decodeToWav(file, base + \'.15fps\');\n        if (audio) audioNote = \'audio via decodeAudioData\';\n      } catch (e) { audio = null; }\n    }\n    if (!audio) audioNote = \'no audio decoded (capture \' + (audioHow || \'unavailable\') +\n      \', \' + totalSamples + \' samples, peak \' + peak + \')\';\n    return { video, audio, audioNote };\n  } finally {\n    try { v.pause(); } catch (e) {}\n    if (audioCtx) { try { audioCtx.close(); } catch (e) {} }\n    v.removeAttribute(\'src\'); v.load(); v.remove(); URL.revokeObjectURL(url);\n  }\n}\nfunction wavFileFromInt16(chunks, rate, base) {\n  const total = chunks.reduce((a, c) => a + c.length, 0);\n  const wav = new ArrayBuffer(44 + total * 2);\n  const dv = new DataView(wav);\n  const wstr = (o, s) => { for (let i = 0; i < s.length; i++) dv.setUint8(o + i, s.charCodeAt(i)); };\n  wstr(0, \'RIFF\'); dv.setUint32(4, 36 + total * 2, true); wstr(8, \'WAVE\');\n  wstr(12, \'fmt \'); dv.setUint32(16, 16, true); dv.setUint16(20, 1, true);\n  dv.setUint16(22, 1, true); dv.setUint32(24, rate, true);\n  dv.setUint32(28, rate * 2, true); dv.setUint16(32, 2, true); dv.setUint16(34, 16, true);\n  wstr(36, \'data\'); dv.setUint32(40, total * 2, true);\n  let o = 44;\n  for (const c of chunks) for (let i = 0; i < c.length; i++, o += 2) dv.setInt16(o, c[i], true);\n  return new File([wav], base + \'.wav\', { type: \'audio/wav\' });\n}\nasync function decodeToWav(blob, base) {\n  const AC = window.AudioContext || window.webkitAudioContext;\n  if (!AC || !window.OfflineAudioContext) return null;\n  const ctx = new AC();\n  let buf;\n  try {\n    const ab = await blob.arrayBuffer();\n    // Callback form: older Safari decodeAudioData has no Promise.\n    buf = await new Promise((res, rej) => {\n      const p = ctx.decodeAudioData(ab, res, rej);\n      if (p && p.then) p.then(res, rej);\n    });\n  } finally { try { ctx.close(); } catch (e) {} }\n  if (!buf || !buf.duration) return null;\n  const rate = 22050, len = Math.ceil(buf.duration * rate);\n  const off = new OfflineAudioContext(1, len, rate);\n  const src = off.createBufferSource(); src.buffer = buf;\n  src.connect(off.destination); src.start();\n  const rendered = await off.startRendering();\n  const pcm = rendered.getChannelData(0);\n  const chunks = [new Int16Array(pcm.length)];\n  for (let i = 0; i < pcm.length; i++) {\n    const s = Math.max(-1, Math.min(1, pcm[i]));\n    chunks[0][i] = s < 0 ? s * 0x8000 : s * 0x7FFF;\n  }\n  return wavFileFromInt16(chunks, rate, base);\n}\n\nasync function uploadFiles(fileList, category) {\n'),
        ("    let send = file;\n    const st = li.querySelector('.status');", "    let send = file; let sidecar = null; let convertNote = '';\n    const st = li.querySelector('.status');"),
        ("        st.textContent = 'shrinking\\u2026';", "        st.textContent = kind === 'video' ? 'converting video for the board\\u2026' : 'shrinking\\u2026';"),
        ("        send = kind === 'music'\n          ? await shrinkAudio(file, p => { st.textContent = `shrinking ${p}%\\u2026`; })\n          : await shrinkPhoto(file, 'jpeg', 1024, 600);\n      } catch (e) { send = file; }            // couldn't shrink it here: send it as it is", "        if (kind === 'video') {\n          const conv = await convertVideoForBoard(file, p => { st.textContent = `converting video ${p}%\\u2026`; });\n          send = conv.video; sidecar = conv.audio;\n          convertNote = sidecar ? ' (MJPEG + audio, board-playable; ' + (conv.audioNote || '') + ')' : ' (MJPEG, ' + (conv.audioNote || 'no audio decoded') + ')';\n        } else {\n          send = kind === 'music'\n            ? await shrinkAudio(file, p => { st.textContent = `shrinking ${p}%\\u2026`; })\n            : await shrinkPhoto(file, 'jpeg', 1024, 600);\n        }\n      } catch (e) { send = file; sidecar = null;\n        if (kind === 'video') convertNote = ' - could not convert in this browser (' + e.message + '); original uploaded, board cannot play MOV/MP4 - try Safari or convert to MJPEG first';\n      }            // couldn't shrink/convert it here: send it as it is"),
        ('        shrinkSaved += file.size - send.size;', "        if (kind !== 'video') shrinkSaved += file.size - send.size;"),
        ("      if (data) {\n        li.querySelector('.status').textContent = send !== file", "      if (data) {\n        if (sidecar) {\n          st.textContent = 'uploading audio\\u2026';\n          await uploadChunked(sidecar, category, '', p => { st.textContent = 'uploading audio ' + p + '%…'; });\n        }\n        li.querySelector('.status').textContent = (send !== file"),
        ("          ? `done \\u2014 ${shrinkSize(file.size)} \\u2192 ${shrinkSize(send.size)} (${Math.round(100 - send.size * 100 / file.size)}% smaller)`\n          : 'done';", "          ? `done \\u2014 ${shrinkSize(file.size)} \\u2192 ${shrinkSize(send.size)}${send._w ? ' (' + send._w + 'x' + send._h + ')' : ''}`\n          : 'done') + convertNote;"),
        ("function shrinkKind(file, category) {\n  if (!shrinkOn() || typeof shrinkAudio !== 'function') return null;", "function shrinkKind(file, category) {\n  if (!shrinkOn()) return null;\n  if (category === 'Videos' && /\\.(mov|mp4|m4v|webm|mkv|avi|3gp)$/i.test(file.name)) return 'video';\n  if (typeof shrinkAudio !== 'function') return null;"),
        # Convert existing unsupported photos in place (Pictures -> Shrink).
        # Anchors match app.js after the patches above.
        (r"/\.(jpe?g|png|webp|heic|heif|bmp|avif)$/i",
         r"/\.(jpe?g|png|webp|heic|heif|bmp|avif|gif)$/i"),
        ("  el('#shrinkShelfBtn').hidden = !(typeof shrinkAudio === 'function') || (state.category !== 'Music' && state.category !== 'Pictures') || n === 0;",
         "  el('#shrinkShelfBtn').hidden = !(typeof shrinkAudio === 'function') || (state.category !== 'Music' && state.category !== 'Pictures' && state.category !== 'eQSL') || n === 0;\n"
         "  { const un = (state.category === 'Pictures' || state.category === 'eQSL') ? state.files.filter(f => /\\.(avif|webp|heic|heif|gif)$/i.test(f.name)).length : 0;\n"
         "    el('#shrinkShelfBtn').textContent = un ? `Convert ${un} photo${un === 1 ? '' : 's'}...` : 'Shrink...';\n"
         "    el('#shrinkShelfBtn').title = un ? 'Convert AVIF/WebP/HEIC photos already here to JPEG in place, so they display on the board screen' : 'Shrink songs to Opus and photos to JPEG, to free up space'; }"),
        ("  el('#shrinkTitle').textContent = cat === 'Music' ? 'Shrink music' : 'Shrink pictures';",
         "  const unsupported = (cat === 'Pictures' || cat === 'eQSL') ? files.filter(f => /\\.(avif|webp|heic|heif|gif)$/i.test(f.name)).length : 0;\n"
         "  el('#shrinkTitle').textContent = cat === 'Music' ? 'Shrink music' : unsupported ? 'Convert pictures for the board screen' : 'Shrink pictures';"),
        ("    : 'Photos become JPEG fit within the board screen (1024x600, never enlarged), so they display fast on the board. iPhone HEIC and AVIF photos too.';",
         "    : unsupported ? `${unsupported} photo(s) here are AVIF/WebP/HEIC/GIF, which the board screen cannot display (eQSL cards included). Converting saves a JPEG beside each original, in the same folder, then removes the original - even if the JPEG is larger. Other photos shrink to JPEG fit 1024x600 (eQSL cards stay 1600 px, readable).` : 'Photos become JPEG fit within the board screen (1024x600, never enlarged), so they display fast on the board. iPhone HEIC and AVIF photos too.';"),
        ("      if (out === file || out.size >= file.size) { st.textContent = 'already small: left as it is'; continue; }",
         "      const unsupported = (cat === 'Pictures' || cat === 'eQSL') && /\\.(avif|webp|heic|heif|gif)$/i.test(f.name);\n"
         "      if (out === file || (!unsupported && out.size >= file.size)) { st.textContent = 'already small: left as it is'; continue; }"),
        # eQSL cards: convert format only (1600 px), never shrink to screen size.
        # Pictures batch shrink fits 1024x600, and a dimension shrink counts even
        # if the re-encoded bytes happen to grow.
        ("        ? await shrinkAudio(file, p => { st.textContent = `shrinking ${p}%`; })\n        : await shrinkPhoto(file, 'jpeg', 1024, 600);",
         "        ? await shrinkAudio(file, p => { st.textContent = `shrinking ${p}%`; })\n        : await shrinkPhoto(file, 'jpeg', cat === 'eQSL' ? 1600 : 1024, cat === 'eQSL' ? 0 : 600);"),
        ("(!unsupported && out.size >= file.size)",
         "(!unsupported && !out._scaled && out.size >= file.size)"),
        ("      await uploadChunked(out, cat, '', p => {",
         "      await uploadChunked(out, cat, out.name, p => {  /* relpath: same folder as original, e.g. eQSL/ */"),
        ("      if (removeOrig) {",
         "      if ((removeOrig || unsupported) && out.name !== f.name) {  // unsupported: always in place, original goes once JPEG is saved"),
        ("      st.innerHTML = `${shrinkSize(file.size)} \u2192 ${shrinkSize(out.size)} <b class=\"ok\">${Math.round(100 - out.size * 100 / file.size)}% smaller</b>`;",
         "      st.innerHTML = unsupported ? `${shrinkSize(file.size)} \u2192 ${shrinkSize(out.size)} <b class=\"ok\">converted to JPEG - displays on the board</b>` : `${shrinkSize(file.size)} \u2192 ${shrinkSize(out.size)} <b class=\"ok\">${Math.round(100 - out.size * 100 / file.size)}% smaller</b>`;"),
        ("st.innerHTML = unsupported ? `${shrinkSize(file.size)} \u2192 ${shrinkSize(out.size)}",
         "st.innerHTML = unsupported ? `${shrinkSize(file.size)} \u2192 ${shrinkSize(out.size)}${out._w ? ' (' + out._w + 'x' + out._h + ')' : ''}"),
        ("    const st = await (await fetch('/api/upload-status?' + qs)).json();",
         "    const ctl = new AbortController(); const to = setTimeout(() => ctl.abort(), 10000);\n    const st = await (await fetch('/api/upload-status?' + qs, { signal: ctl.signal })).json();\n    clearTimeout(to);"),
        ('      if (++fails > 8) throw e;',
         '      if (++fails > 24) throw e;   // survive a board reboot + Wi-Fi rejoin, resyncing from .part'),
        ('      await new Promise(r => setTimeout(r, Math.min(15000, 1000 * Math.pow(2, fails))));',
         '      await new Promise(r => setTimeout(r, Math.min(15000, 1000 * Math.pow(2, Math.min(fails, 4)))));'),
        ("async function uploadFiles(fileList, category) {\n\n  category = category || el('#categorySelect').value;\n  const list = el('#uploadList');",
         '// Dragging a whole folder: walk the dropped directory entries (dataTransfer.files\n// alone loses the Artist/Album structure), keeping each file\'s relative path with\n// the dropped folder\'s own name stripped, like /upload-folder. The queue then runs\n// up to 3 passes over ONLY the files still missing: completed files answer\n// skipped, part files resume from .part, so a drop never restarts the folder.\nasync function droppedEntries(dt) {\n  const items = dt && dt.items ? [...dt.items] : [];\n  const entries = items.map(i => i.webkitGetAsEntry && i.webkitGetAsEntry()).filter(Boolean);\n  if (!entries.some(e => e.isDirectory)) return [...(dt.files || [])].map(file => ({ file, relpath: \'\' }));\n  const out = [];\n  const walk = async (entry, prefix) => {\n    if (entry.isFile) {\n      const file = await new Promise((res, rej) => entry.file(res, rej));\n      if (!file.name.startsWith(\'.\')) out.push({ file, relpath: prefix + file.name });\n    } else if (entry.isDirectory) {\n      const reader = entry.createReader();\n      for (;;) {\n        const batch = await new Promise((res, rej) => reader.readEntries(res, rej));\n        if (!batch.length) break;\n        for (const e of batch) await walk(e, prefix + entry.name + \'/\');\n      }\n    }\n  };\n  for (const e of entries) await walk(e, \'\');\n  // strip the dropped folder\'s own name when paths are nested (Music/Artist/Album -> Artist/Album)\n  return out.map(({ file, relpath }) => ({ file, relpath: relpath.includes(\'/\') ? relpath.slice(relpath.indexOf(\'/\') + 1) : relpath }));\n}\nasync function uploadFiles(fileList, category) {\n  category = category || el(\'#categorySelect\').value;\n  let remaining = [...fileList].map(x => x && x.file ? x : { file: x, relpath: (x.webkitRelativePath || \'\').split(\'/\').slice(1).join(\'/\') });\n  for (let pass = 1; pass <= 3 && remaining.length; pass++) {\n    if (pass > 1) await new Promise(r => setTimeout(r, 5000));\n    remaining = await uploadFilesOnce(remaining, category);\n  }\n  if (remaining.length) {\n    const li = document.createElement(\'li\');\n    li.innerHTML = `<span>${remaining.length} file(s) still missing</span><span class="status err">drag the folder again: only these are retried</span>`;\n    el(\'#uploadList\').appendChild(li);\n  }\n}\nasync function uploadFilesOnce(entries, category) {\n  const failed = [];\n  const list = el(\'#uploadList\');'),
        ("  for (const file of fileList) {\n    const li = document.createElement('li');",
         "  for (const entry of entries) {\n    const file = entry.file;\n    const li = document.createElement('li');"),
        ("        ? await uploadChunked(send, category, '', (p, retry) => { st.textContent = (retry ? 'connection dropped, retrying ' : 'uploading ') + p + '%…'; })",
         "        ? await uploadChunked(send, category, entry.relpath ? entry.relpath.replace(/[^/]*$/, send.name) : '', (p, retry) => { st.textContent = (retry ? 'connection dropped, retrying ' : 'uploading ') + p + '%…'; })"),
        ("          await uploadChunked(sidecar, category, '', p => { st.textContent = 'uploading audio ' + p + '%…'; });",
         "          await uploadChunked(sidecar, category, entry.relpath ? entry.relpath.replace(/[^/]*$/, sidecar.name) : '', p => { st.textContent = 'uploading audio ' + p + '%…'; });"),
        ("    } catch (err) {\n      li.querySelector('.status').textContent = 'failed';",
         "    } catch (err) {\n      failed.push(entry);\n      li.querySelector('.status').textContent = 'failed - will retry';"),
        ("  if (shrinkSaved > 0) el('#shrinkSaved').textContent = `Shrinking has saved ${shrinkSize(shrinkSaved)} so far.`;\n  loadCategories();\n  if (category === state.category) loadFiles();\n}",
         "  if (shrinkSaved > 0) el('#shrinkSaved').textContent = `Shrinking has saved ${shrinkSize(shrinkSaved)} so far.`;\n  loadCategories();\n  if (category === state.category) loadFiles();\n  return failed;\n}"),
        ("dropzone.addEventListener('drop', (e) => {\n  e.preventDefault();\n  dropzone.style.borderColor = '';\n  uploadFiles(e.dataTransfer.files);\n});",
         "dropzone.addEventListener('drop', async (e) => {\n  e.preventDefault();\n  dropzone.style.borderColor = '';\n  uploadFiles(await droppedEntries(e.dataTransfer));\n});"),
        ('        uploadFiles(e.dataTransfer.files, cat.name);',
         '        droppedEntries(e.dataTransfer).then(entries => uploadFiles(entries, cat.name));'),
        # 3.6.61: CRC-verified uploads, player error reporting, damaged-song badge
        ('async function uploadChunked(file, category, relpath, onPct) {',
         'const crcTab = (() => { const t = new Uint32Array(256); for (let i = 0; i < 256; i++) { let c = i; for (let k = 0; k < 8; k++) c = c & 1 ? 0xEDB88320 ^ (c >>> 1) : c >>> 1; t[i] = c >>> 0; } return t; })();\nasync function fileCrc(file) {\n  let crc = 0xFFFFFFFF; const CH = 1024 * 1024;\n  for (let o = 0; o < file.size; o += CH) {\n    const b = new Uint8Array(await file.slice(o, Math.min(file.size, o + CH)).arrayBuffer());\n    for (let i = 0; i < b.length; i++) crc = crcTab[(crc ^ b[i]) & 255] ^ (crc >>> 8);\n  }\n  return (crc ^ 0xFFFFFFFF) >>> 0;\n}\nasync function uploadChunked(file, category, relpath, onPct) {'),
        ("  const qs = 'category=' + encodeURIComponent(category) + '&name=' + encodeURIComponent(file.name) +\n             '&relpath=' + encodeURIComponent(relpath || '') + '&total=' + file.size;",
         "  const qs = 'category=' + encodeURIComponent(category) + '&name=' + encodeURIComponent(file.name) +\n             '&relpath=' + encodeURIComponent(relpath || '') + '&total=' + file.size + '&crc=' + await fileCrc(file);"),
        ('      if (res.status === 409) { offset = Math.min(j.have || 0, file.size); continue; }',
         "      if (res.status === 409) { offset = Math.min(j.have || 0, file.size); continue; }\n      if (res.status === 422) { offset = 0; if (++fails > 24) throw new Error('checksum mismatch'); continue; }"),
        ('function playTrackFile(f, renderedIndex) {\n  musicIntentPlaying = true;\n  audio.src = f.url;\n  audio.play().catch(() => { /* superseded by a newer track before it started -- expected when skipping quickly */ });',
         "function playTrackFile(f, renderedIndex) {\n  musicIntentPlaying = true;\n  const ext = (f.name.split('.').pop() || '').toLowerCase();\n  const mime = { opus: 'audio/ogg; codecs=opus', ogg: 'audio/ogg', oga: 'audio/ogg', mp3: 'audio/mpeg', m4a: 'audio/mp4', aac: 'audio/aac', wav: 'audio/wav', flac: 'audio/flac' }[ext];\n  const unplayable = mime && document.createElement('audio').canPlayType(mime) === '';\n  audio.src = f.url;\n  audio.play().catch(e => {\n    if (e && e.name === 'AbortError') return;   // superseded by a newer track\n    el('#miniTitle').textContent = (f.bad ? 'Damaged file - re-upload: '\n      : unplayable ? 'This browser cannot play ' + ext.toUpperCase() + ' (try Chrome, or the board speaker): '\n      : 'Could not play: ') + f.name;\n    setPlayPauseIcon(false);\n  });\n  if (f.bad || unplayable) setTimeout(() => {\n    if (audio.paused && state.currentTrackName === f.name)\n      el('#miniTitle').textContent = (f.bad ? 'Damaged file - re-upload: '\n        : 'This browser cannot play ' + ext.toUpperCase() + ' (try Chrome, or the board speaker): ') + f.name;\n  }, 1500);"),
        ('          <span class="track-meta">${f.sizeLabel}</span>',
         '          <span class="track-meta">${f.bad ? \'<b title="Header does not match the file type - re-upload this song">&#9888; damaged</b> \' : \'\'}${f.sizeLabel}</span>'),
        ('    const res = await fetch(src);',
         '    // Let playback get going first: fetching the whole song for the bars\n    // at the same moment as the <audio> range requests starves the start\n    // (slow load / failed start on a busy board, 2026-12-21).\n    await new Promise(r => setTimeout(r, 4000));\n    if (pcmViz.src !== src) return;\n    const res = await fetch(src);'),
        # 3.6.65: Delete All per shelf (Wayne: until formats settle).
        # Button injected beside Shrink; type-DELETE confirm with count.
        ("  el('#clearArtBtn').hidden = !isSongShelf(state.category) || !state.files.some(f => f.artUrl);",
         "  el('#clearArtBtn').hidden = !isSongShelf(state.category) || !state.files.some(f => f.artUrl);\n"
         "  { let db = el('#deleteAllBtn');\n"
         "    if (!db) { db = document.createElement('button'); db.id = 'deleteAllBtn';\n"
         "      db.className = el('#shrinkShelfBtn').className; db.style.color = '#e5484d';\n"
         "      el('#shrinkShelfBtn').parentNode.insertBefore(db, el('#shrinkShelfBtn').nextSibling);\n"
         "      db.onclick = async () => { const cat = state.category, n = state.files.length;\n"
         "        const typed = prompt('Delete ALL ' + n + ' item(s) on the ' + cat + ' shelf, including subfolders?\\nThis cannot be undone. Type DELETE to confirm:');\n"
         "        if (typed !== 'DELETE') return;\n"
         "        db.disabled = true; db.textContent = 'Deleting...';\n"
         "        try { const r = await fetch('/api/files/' + encodeURIComponent(cat) + '/delete-all', { method: 'DELETE' });\n"
         "          const j = await r.json().catch(() => ({}));\n"
         "          if (!r.ok) throw new Error(j.error || ('HTTP ' + r.status));\n"
         "          alert('Deleted ' + j.deleted + ' file(s) from ' + cat + (j.failed ? (', ' + j.failed + ' failed') : '') + '.');\n"
         "        } catch (e) { alert('Delete all failed: ' + e.message); }\n"
         "        db.disabled = false; loadCategories(); loadFiles(); }; }\n"
         "    db.hidden = state.files.length === 0;\n"
         "    db.textContent = 'Delete all (' + state.files.length + ')';\n"
         "    db.title = 'Delete every file on this shelf (asks you to type DELETE)'; }"),
        # Links to the P4 firmware's own pages (p4_webmedia.cpp / p4_books.cpp) under Tools.
        ("    item.addEventListener('click', () => selectTool(tool.key));\n    nav.appendChild(item);\n  });\n}",
         "    item.addEventListener('click', () => selectTool(tool.key));\n    nav.appendChild(item);\n  });\n"
         "  [['Radio + shortwave', '/radio', '#FFE066'], ['Books (LibriVox)', '/books', '#E8A0FF'], ['Read + read aloud', '/read', '#7EE8D8']].forEach(([label, href, color]) => {\n"
         "    const a = document.createElement('a'); a.className = 'shelf-item'; a.href = href; a.style.textDecoration = 'none'; a.style.color = 'inherit';\n"
         "    a.style.setProperty('--cat-color', color); a.innerHTML = `<span class=\"swatch\"></span><span class=\"label\">${label}</span>`;\n"
         "    nav.appendChild(a);\n  });\n}"),
    ],
    'board.js.gz': [
        ("// The Shelf for Heltec V4 (and V3): small touches on top of The Shelf's own page.",
         "// The Shelf for Waveshare ESP32-P4 7in: small touches on top of The Shelf's own page."),
        ("p.textContent = 'running on a Heltec V4';",
         "p.textContent = 'running on a Waveshare ESP32-P4 7in';"),
        ('<span class="chip">V4</span><span><b>Heltec V4</b>',
         '<span class="chip">P4</span><span><b>Waveshare ESP32-P4 7in</b>'),
        # Pictures/eQSL tiles retry like cover art (board answers 503 when its
        # stream cap is full instead of evicting an image mid-load), and a
        # picture that still fails says so instead of a broken-image icon.
        ("const isArt = img => /\\/data-files\\/(album-art|video-thumbs|file-thumbs)\\//.test(img.getAttribute('src') || '');",
         "const isArt = img => /\\/data-files\\/(album-art|video-thumbs|file-thumbs)\\//.test(img.getAttribute('src') || '') || /\\/shared\\/(Pictures|eQSL)\\//.test(img.getAttribute('src') || '');"),
        ("    if (n >= 4) return;",
         "    if (n >= 6) { img.alt = 'Could not load this picture - the board was busy. Tap to retry.'; img.title = img.alt; img.style.minHeight = '60px'; img.addEventListener('click', () => { img.dataset.artRetry = 0; const u = new URL(img.getAttribute('src'), location.href); u.searchParams.set('r', Date.now() % 100000); img.src = u.pathname + u.search; }, { once: true }); return; }"),
    ],
    'index.html.gz': [
        ("<title>The Shelf · Heltec V4</title>", "<title>The Shelf · ESP32-P4 7in</title>"),
        ("Shrink songs to Opus and photos to AVIF, to free up space",
         "Shrink songs to Opus and photos to JPEG, to free up space"),
        ("photos become AVIF (often 90%+ smaller). Done right here in your browser.",
         "photos become JPEG fit to the board screen (1024x600, so they load fast). Done right here in your browser."),
        ('<span><strong>Shrink music and photos first</strong> &mdash; songs become Opus (about 60% smaller, album art kept),\n      photos become JPEG fit to the board screen (1024x600, so they load fast). Done right here in your browser.</span>', '<span><strong>Shrink/convert first</strong> &mdash; songs become Opus (about 60% smaller, album art kept),\n      photos become JPEG fit to the board screen (1024x600, so they load fast), and MOV/MP4 videos become\n      board-playable MJPEG + audio (the board cannot decode H.264/HEVC; conversion needs a browser\n      that can play the video - Safari for iPhone HEVC - and clips up to 10 minutes).\n      Done right here in your browser.</span>'),
    ],
    'shrink/photo.js.gz': [
        ("// Photo shrinker (The Shelf): resizes in the browser and saves as AVIF (WebP if no AVIF encoder can be loaded).",
         "// Photo shrinker (The Shelf): resizes in the browser; the P4 build asks for JPEG fit within the 1024x600 board screen (AVIF cannot display on the board)."),
        # shrinkPhoto(f, fmt, maxW, maxH): fit within maxW x maxH (maxH 0/absent =
        # longer-side cap, used for eQSL cards at 1600). Never upscales.
        ("// fmt 'jpeg' or 'avif'; maxPx: the longer side. Resolves to a new File, or the original when that's already smaller.\nfunction shrinkPhoto(f,fmt,maxPx){\n return photoBitmap(f).then(function(img){\n  var s=Math.min(1,maxPx/Math.max(img.width,img.height)),w=Math.max(1,Math.round(img.width*s)),h=Math.max(1,Math.round(img.height*s));",
         "// fmt 'jpeg' or 'avif'; fit within maxW x maxH (maxH 0 = longer-side cap). Never upscales.\n// Resolves to a new File (with _w/_h/_scaled set), or the original when it already fits and is smaller.\nfunction shrinkPhoto(f,fmt,maxW,maxH){\n return photoBitmap(f).then(function(img){\n  var s=maxH?Math.min(1,maxW/img.width,maxH/img.height):Math.min(1,maxW/Math.max(img.width,img.height)),w=Math.max(1,Math.round(img.width*s)),h=Math.max(1,Math.round(img.height*s));"),
        # no white fill up front: PNG keeps transparency; JPEG composites white behind
        ("  if(fmt=='jpeg'){g.fillStyle='#fff';g.fillRect(0,0,w,h);}                    // (JPEG has no transparency)\n  g.drawImage(img,0,0,w,h);",
         "  g.drawImage(img,0,0,w,h);"),
        (":new Promise(function(r){cv.toBlob(r,'image/jpeg',0.82);});",
         ":(function(){var jpg=function(){g.globalCompositeOperation='destination-over';g.fillStyle='#fff';g.fillRect(0,0,w,h);g.globalCompositeOperation='source-over';return new Promise(function(r){cv.toBlob(r,'image/jpeg',0.85);});};"
         "if(/\\.png$/i.test(f.name))return new Promise(function(r){cv.toBlob(r,'image/png');}).then(function(p){return jpg().then(function(j){return (p&&j&&p.size<j.size)?p:j;});});"
         "return jpg();})();"),
        ("   var ext=b.type=='image/avif'?'.avif':b.type=='image/webp'?'.webp':'.jpg';",
         "   var ext=b.type=='image/avif'?'.avif':b.type=='image/webp'?'.webp':b.type=='image/png'?'.png':'.jpg';"),
        ("   var sameKind=(ext=='.jpg'&&/\\.jpe?g$/i.test(f.name))||(ext!='.jpg'&&new RegExp('\\\\'+ext+'$','i').test(f.name));\n   if(b.size>=f.size&&sameKind)return f;                                     // already small\n   return new File([b],f.name.replace(/\\.[^.]+$/,'')+ext,{type:b.type});",
         "   var sameKind=(ext=='.jpg'&&/\\.jpe?g$/i.test(f.name))||(ext!='.jpg'&&new RegExp('\\\\'+ext+'$','i').test(f.name));\n"
         "   if(s>=1&&b.size>=f.size&&sameKind){f._w=w;f._h=h;f._scaled=false;return f;}   // already fits and smaller\n"
         "   var out=new File([b],f.name.replace(/\\.[^.]+$/,'')+ext,{type:b.type});out._w=w;out._h=h;out._scaled=s<1;return out;"),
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
        assert "shrinkPhoto(file, 'avif'" not in app and "shrinkPhoto(file, 'jpeg', 1024, 600)" in app
        assert "cat === 'eQSL' ? 1600 : 1024" in app and '1600 px on the longer side' not in app
        photo = gzip.open(os.path.join(y, 'shrink/photo.js.gz'), 'rt', encoding='utf-8').read()
        assert 'function shrinkPhoto(f,fmt,maxW,maxH)' in photo and 'maxW/img.width,maxH/img.height' in photo
        assert "'image/jpeg',0.85" in photo and 'out._scaled=s<1' in photo and 'image/png' in photo
        assert 'convertVideoForBoard' in app and "return 'video'" in app and '.15fps.mjpeg' in app and '1008 / v.videoWidth' in app
        assert 'createMediaElementSource' in app and 'MediaRecorder' in app and 'extractWavSidecar' not in app
        assert 'droppedEntries' in app and 'uploadFilesOnce' in app and 'fails > 24' in app
        assert 'fileCrc' in app and '&crc=' in app and 'checksum mismatch' in app
        assert 'Let playback get going first' in app
        assert 'cannot play' in app and 'Damaged file' in app and 'f.bad' in app
        assert 'Convert ${un} photo' in app and 'converted to JPEG - displays on the board' in app
        assert '(!unsupported && !out._scaled && out.size >= file.size)' in app and "state.category !== 'eQSL'" in app and 'uploadChunked(out, cat, out.name' in app
        assert "waitEvent(v, 'seeked'" not in app and 'await v.play()' in app  # playback capture, not seek
        board = gzip.open(os.path.join(y, 'board.js.gz'), 'rt', encoding='utf-8').read()
        assert 'shared\\/(Pictures|eQSL)' in board and 'Could not load this picture' in board
        assert 'deleteAllBtn' in app and 'delete-all' in app
        assert "'/radio'" in app and "'/read'" in app
        assert 'Waveshare ESP32-P4 7in' in board and 'running on a Heltec' not in board
        with open(dst, 'wb') as f:
            f.write(gzip.compress(open(out, 'rb').read(), 9, mtime=0))
    print(f'patched www -> {dst} ({size} bytes image)')

if __name__ == '__main__':
    main()
