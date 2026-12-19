# Wiring diagrams for a 0.96" BI-COLOR I2C OLED (SSD1306 128x64: the top 16 rows glow yellow, the
# other 48 blue) on the ESP32 boards that take an add-on screen:
#   * 38-pin ESP32 dev board (NodeMCU-32S / DevKitC): four wires to GND, 3V3, GPIO 22 (SCL), GPIO 21 (SDA)
#   * the same board, screen plugged straight onto 27 · 14 · 12 · GND (turned around, no wires)
#   * Seeed XIAO ESP32S3 (+ Wio-SX1262): GND, 3V3, D5 (SCL), D4 (SDA)
# The Heltec V3 / V4 have their own screen built in, so they're not drawn.
# A bi-color screen wires exactly like a white or blue one; the colours are fixed in the glass.
#
#   python3 oled_bicolor_diagrams.py <out dir> shelf|tidyos|tidypro
# writes oled-bicolor-<app>-esp32.svg, -esp32-inline.svg and -xiao.svg (convert with rsvg-convert).
import sys

YEL, BLU = '#ffd23f', '#43b8ff'
APPS = {
    'shelf':   dict(name='The Shelf', esp32=('THE SHELF  ESP32', ['TheShelf32c', 'http://10.1.1.250']),
                    xiao=('THE SHELF  XIAO', ['shelf-xiao-xxxx', 'http://10.1.1.250']),
                    wake='a short press of BOOT wakes it', xwake='a press of the Wio-SX1262\'s button wakes it',
                    xnote='Nothing else uses D4 / D5: the microSD card is on D7–D10, shared with the radio.'),
    'tidyos':  dict(name='TidyOS', esp32=('TidyOS      12:45', ['TidyOS-A93160', 'http://10.1.1.250']),
                    xiao=('TidyOS XIAO 12:45', ['TidyOS-xxxxxx', 'http://10.1.1.250']),
                    wake='BOOT wakes it (tap once to hold a page, twice for the next)', xwake='', xnote=''),
    'tidypro': dict(name='TidyOS Pro', esp32=('TidyOS Pro  12:45', ['TidyOS-xxxxxx', 'http://10.1.1.250']),
                    xiao=('TidyOS Pro  12:45', ['TidyOS-xxxxxx', 'http://10.1.1.250']),
                    wake='a press of PRG wakes it', xwake='a press of PRG (the Wio-SX1262\'s button) wakes it',
                    xnote='Nothing else uses D4 / D5: the microSD card is on D7–D10 (shared with the radio), the VGA pins are D0–D3 and D6.'),
}
TOP = ['GND', '23', '22', 'TX', 'RX', '21', 'GND', '19', '18', '5', '17', '16', '4', '0', '2', '15', 'D1', 'D0', 'CLK']
BOT = ['3V3', 'EN', 'VP', 'VN', '34', '35', '32', '33', '25', '26', '27', '14', '12', 'GND', '13', 'D2', 'D3', 'CMD', '5V']
FONT = 'Segoe UI,Roboto,Helvetica,Arial,sans-serif'
MONO = 'Consolas,Menlo,monospace'


def head(W, H, title, subs):
    o = [f'<svg xmlns="http://www.w3.org/2000/svg" width="{W}" height="{H}" viewBox="0 0 {W} {H}" font-family="{FONT}">',
         f'<rect width="{W}" height="{H}" fill="#0b0f14"/>',
         f'<text x="40" y="44" fill="#fff" font-size="28" font-weight="700">{title}</text>']
    for n, s in enumerate(subs):
        o.append(f'<text x="40" y="{74 + n * 24}" fill="#7f93a8" font-size="16">{s}</text>')
    return o


def glass(o, x, y, w, h, yline, blines, flip=False):
    """The screen's glass: yellow strip (top 16 of 64 rows), a thin dark gap, then the blue area."""
    o.append(f'<rect x="{x}" y="{y}" width="{w}" height="{h}" rx="4" fill="#05070a" stroke="#2a2f36" stroke-width="3"/>')
    ys = h * 16 / 64
    g = f' transform="rotate(180 {x + w / 2} {y + h / 2})"' if flip else ''
    o.append(f'<g{g}>')
    o.append(f'<rect x="{x + 6}" y="{y + 5}" width="{w - 12}" height="{ys - 8}" fill="{YEL}" fill-opacity="0.08"/>')
    o.append(f'<line x1="{x + 6}" y1="{y + ys}" x2="{x + w - 6}" y2="{y + ys}" stroke="#1a1f26" stroke-width="3"/>')
    o.append(f'<rect x="{x + 6}" y="{y + ys + 3}" width="{w - 12}" height="{h - ys - 8}" fill="{BLU}" fill-opacity="0.06"/>')
    fs = max(12, int(w / 17))
    o.append(f'<text x="{x + w / 2}" y="{y + ys / 2 + fs * 0.35}" fill="{YEL}" font-size="{fs}" font-weight="700" font-family="{MONO}" text-anchor="middle">{yline}</text>')
    for n, l in enumerate(blines):
        o.append(f'<text x="{x + w / 2}" y="{y + ys + (h - ys) * (n + 1) / (len(blines) + 1) + fs * 0.35}" fill="{BLU}" font-size="{fs}" font-family="{MONO}" text-anchor="middle">{l}</text>')
    o.append('</g>')


def legend(o, ly, items, lines):
    x = 40
    for a, b, c in items:
        t = f'{a} → {b}'
        o.append(f'<rect x="{x}" y="{ly - 14}" width="22" height="8" rx="4" fill="{c}"/>')
        o.append(f'<text x="{x + 30}" y="{ly - 6}" fill="#d7e3ee" font-size="16" font-weight="600">{t}</text>')
        x += 30 + len(t) * 8.8 + 26
    for n, l in enumerate(lines):
        o.append(f'<text x="40" y="{ly + 28 + n * 20}" fill="#7f93a8" font-size="14">{l}</text>')


def esp32_board(o, bx, by, bw, bh, used, show_used_names=True):
    px0 = bx + 70; pstep = (bw - 140) / 18
    pinx = lambda i: px0 + i * pstep
    topy = by + 28; boty = by + bh - 28
    o.append(f'<rect x="{bx}" y="{by}" width="{bw}" height="{bh}" rx="12" fill="#141a22" stroke="#3a4a5c" stroke-width="3"/>')
    o.append(f'<rect x="{bx + bw - 12}" y="{by + bh / 2 - 32}" width="46" height="64" rx="8" fill="#9aa4ae" stroke="#5f6b78" stroke-width="3"/>')
    o.append(f'<text x="{bx + bw + 11}" y="{by + bh / 2 + 56}" fill="#7f93a8" font-size="14" text-anchor="middle">USB</text>')
    o.append(f'<rect x="{bx + 90}" y="{by + 70}" width="330" height="160" rx="6" fill="#b9c0c8" stroke="#7d8793" stroke-width="3"/>')
    o.append(f'<path d="M{bx + 100},{by + 90} h50 v40 h-30 v40 h30 v40 h-50" fill="none" stroke="#d4af37" stroke-width="5"/>')
    o.append(f'<text x="{bx + 290}" y="{by + 148}" fill="#2a2f36" font-size="20" font-weight="700" text-anchor="middle">ESP32-WROOM-32</text>')
    o.append(f'<text x="{bx + 290}" y="{by + 176}" fill="#4b5563" font-size="14" text-anchor="middle">antenna end</text>')
    o.append(f'<rect x="{bx + 560}" y="{by + 120}" width="40" height="40" rx="6" fill="#2b3a4b"/><text x="{bx + 580}" y="{by + 190}" fill="#7f93a8" font-size="13" text-anchor="middle">BOOT (IO0)</text>')
    o.append(f'<rect x="{bx + 680}" y="{by + 120}" width="40" height="40" rx="6" fill="#2b3a4b"/><text x="{bx + 700}" y="{by + 190}" fill="#7f93a8" font-size="13" text-anchor="middle">EN</text>')
    for row, names, y, ty in (('top', TOP, topy, topy + 32), ('bot', BOT, boty, boty - 20)):
        for i, name in enumerate(names):
            x = pinx(i); col = used.get((row, i))
            if col:
                o.append(f'<circle cx="{x}" cy="{y}" r="11" fill="{col}" stroke="{col}" stroke-width="3"/>')
                if show_used_names:
                    o.append(f'<text x="{x}" y="{ty}" fill="#fff" font-size="14" font-weight="700" text-anchor="middle">{name}</text>')
            else:
                o.append(f'<circle cx="{x}" cy="{y}" r="8" fill="#0b0f14" stroke="#6b7d90" stroke-width="3"/>')
                o.append(f'<text x="{x}" y="{ty}" fill="#6b7d90" font-size="12" text-anchor="middle">{name}</text>')
    return pinx, topy, boty


def module(o, sx, sy, sw, sh, pins, spx, yline, blines):
    o.append(f'<rect x="{sx}" y="{sy}" width="{sw}" height="{sh}" rx="12" fill="#1d4f8f" stroke="#3a78c2" stroke-width="3"/>')
    glass(o, sx + 30, sy + 70, sw - 60, 150, yline, blines)
    o.append(f'<text x="{sx + sw / 2}" y="{sy + sh + 24}" fill="#a9c7ee" font-size="14" text-anchor="middle">0.96" bi-color I2C OLED (yellow strip on top, blue below)</text>')
    for k, lab in enumerate(pins):
        x = spx(k)
        o.append(f'<circle cx="{x}" cy="{sy + 24}" r="10" fill="#d4af37" stroke="#8a6d1d" stroke-width="2"/>')
        o.append(f'<text x="{x}" y="{sy + 56}" fill="#fff" font-size="14" font-weight="700" text-anchor="middle">{lab}</text>')


def svg_esp32(app):
    a = APPS[app]
    W, H = 1200, 1010
    bx, by, bw, bh = 170, 500, 860, 300
    sx, sy, sw, sh = 250, 165, 330, 250
    sd = [('GND', 'GND', '#9aa4ae', 'top', 0), ('VCC', '3V3', '#ff5a5a', 'bot', 0),
          ('SCL', 'GPIO 22', '#3aa0ff', 'top', 2), ('SDA', 'GPIO 21', '#4cd964', 'top', 5)]
    spx = lambda k: sx + 95 + k * 48
    o = head(W, H, f'Bi-color OLED screen → {a["name"]} on an ESP32 (NodeMCU / DevKitC)',
             ['Four wires: GND, VCC to 3V3, SCL to GPIO 22, SDA to GPIO 21. Found by itself on the next start.'])
    module(o, sx, sy, sw, sh, [c[0] for c in sd], spx, *a['esp32'])
    pinx, topy, boty = esp32_board(o, bx, by, bw, bh, {(c[3], c[4]): c[2] for c in sd})
    for k, (lab, pin, col, row, idx) in enumerate(sd):
        x1, y1 = spx(k), sy + 14
        if row == 'top':
            x2, y2 = pinx(idx), topy - 12
            ox = sx + sw + 40 + k * 26
            o.append(f'<path d="M{x1},{y1} L{x1},{sy - 20 - k * 10} L{ox},{sy - 20 - k * 10} L{ox},{by - 40} C{ox},{by - 10} {x2},{by - 40} {x2},{y2}" fill="none" stroke="{col}" stroke-width="6" stroke-linecap="round" stroke-linejoin="round"/>')
        else:
            x2, y2 = pinx(idx), boty + 12; lx = bx - 50
            o.append(f'<path d="M{x1},{y1} L{x1},{sy - 50} L{lx},{sy - 50} L{lx},{by + bh + 40} Q{lx},{by + bh + 60} {lx + 20},{by + bh + 60} L{x2 - 20},{by + bh + 60} Q{x2},{by + bh + 60} {x2},{by + bh + 40} L{x2},{y2}" fill="none" stroke="{col}" stroke-width="6" stroke-linecap="round" stroke-linejoin="round"/>')
    legend(o, 905, [(c[0], c[1], c[2]) for c in sd],
           ['Same wiring as a white or blue screen: the yellow and blue are fixed in the glass. Go by the names printed on YOUR screen',
            '(some bi-color boards read VCC · GND · SCL · SDA). Use 3V3, not 5V/VIN. The microSD card (5, 17, 18, 19, 23) is unaffected.',
            f'The screen sleeps after 5 minutes: {a["wake"]}.'])
    o.append('</svg>')
    return '\n'.join(o)


def svg_esp32_inline(app):
    a = APPS[app]
    W, H = 1200, 680
    bx, by, bw, bh = 170, 170, 860, 300
    sd = [('SDA', 'GPIO 27', '#4cd964', 10), ('SCL', 'GPIO 14', '#3aa0ff', 11), ('VCC', 'GPIO 12', '#ff5a5a', 12), ('GND', 'GND', '#9aa4ae', 13)]
    o = head(W, H, f'Bi-color OLED in line → {a["name"]} on an ESP32 (38-pin NodeMCU)',
             ['No wires: the screen plugs straight onto 27 · 14 · 12 · GND on the bottom row, turned around so its GND lands on GND.',
              'The board powers it from GPIO 12, looks for a screen on 21/22 first, then here, and turns the picture round to match.'])
    pinx, topy, boty = esp32_board(o, bx, by, bw, bh, {('bot', c[3]): c[2] for c in sd}, show_used_names=False)
    mx0, mx1 = pinx(10) - 60, pinx(13) + 60
    sw2, sh2 = mx1 - mx0, 250
    sx2, sy2 = mx0, boty + 30 - sh2
    o.append(f'<rect x="{sx2}" y="{sy2}" width="{sw2}" height="{sh2}" rx="12" fill="#1d4f8f" fill-opacity="0.94" stroke="#3a78c2" stroke-width="3"/>')
    # the module is upside down (header along its bottom edge), so its yellow strip is now at the
    # bottom of the glass; the firmware flips the picture, so the text still reads the right way up
    gx, gy, gw, gh = sx2 + 24, sy2 + 26, sw2 - 48, 150
    o.append(f'<rect x="{gx}" y="{gy}" width="{gw}" height="{gh}" rx="4" fill="#05070a" stroke="#2a2f36" stroke-width="3"/>')
    ys = gh * 16 / 64
    yline, blines = a['esp32']
    fs = 13
    o.append(f'<rect x="{gx + 6}" y="{gy + 5}" width="{gw - 12}" height="{gh - ys - 8}" fill="{BLU}" fill-opacity="0.06"/>')
    o.append(f'<line x1="{gx + 6}" y1="{gy + gh - ys}" x2="{gx + gw - 6}" y2="{gy + gh - ys}" stroke="#1a1f26" stroke-width="3"/>')
    o.append(f'<rect x="{gx + 6}" y="{gy + gh - ys + 3}" width="{gw - 12}" height="{ys - 8}" fill="{YEL}" fill-opacity="0.08"/>')
    o.append(f'<text x="{gx + gw / 2}" y="{gy + gh - ys / 2 + fs * 0.35}" fill="{YEL}" font-size="{fs}" font-weight="700" font-family="{MONO}" text-anchor="middle">{yline.split("  ")[0]}</text>')
    for n, l in enumerate(blines):
        o.append(f'<text x="{gx + gw / 2}" y="{gy + (gh - ys) * (n + 1) / (len(blines) + 1) + fs * 0.35}" fill="{BLU}" font-size="{fs}" font-family="{MONO}" text-anchor="middle">{l}</text>')
    o.append(f'<text x="{sx2 + sw2 / 2}" y="{by + bh + 56}" fill="#a9c7ee" font-size="14" text-anchor="middle">turned around, the yellow strip ends up along the BOTTOM of the picture (blue on top)</text>')
    for lab, pin, col, idx in sd:
        x = pinx(idx)
        o.append(f'<rect x="{x - 14}" y="{sy2 + sh2 - 58}" width="28" height="7" rx="3" fill="{col}"/>')
        o.append(f'<text x="{x}" y="{sy2 + sh2 - 64}" fill="#fff" font-size="13" font-weight="700" text-anchor="middle">{lab}</text>')
        o.append(f'<circle cx="{x}" cy="{boty}" r="11" fill="{col}" stroke="#d4af37" stroke-width="3"/>')
        o.append(f'<text x="{x}" y="{by + bh + 24}" fill="#fff" font-size="14" font-weight="700" text-anchor="middle">{pin.replace("GPIO ", "")}</text>')
    legend(o, 580, [(c[0], c[1], c[2]) for c in sd],
           ['Only for screens whose pins read GND · VCC · SCL · SDA, and 38-pin boards whose bottom row reads … 27 · 14 · 12 · GND (check first).',
            'If you\'d rather keep the yellow strip on top, use the 4-wire layout instead. The microSD card (5, 17, 18, 19, 23) is unaffected.'])
    o.append('</svg>')
    return '\n'.join(o)


def svg_xiao(app):
    a = APPS[app]
    W, H = 1200, 900
    # XIAO seen from the top, USB-C up: left D0..D6, right 5V GND 3V3 D10 D9 D8 D7
    L = ['D0', 'D1', 'D2', 'D3', 'D4', 'D5', 'D6']
    R = ['5V', 'GND', '3V3', 'D10', 'D9', 'D8', 'D7']
    xb, yb, wb, hb = 620, 230, 330, 470
    rowy = lambda i: yb + 95 + i * 54
    lx, rx = xb + 34, xb + wb - 34
    sd = [('GND', 'GND', '#9aa4ae', 'R', 1), ('VCC', '3V3', '#ff5a5a', 'R', 2),
          ('SCL', 'D5 (GPIO 6)', '#3aa0ff', 'L', 5), ('SDA', 'D4 (GPIO 5)', '#4cd964', 'L', 4)]
    sx, sy, sw, sh = 130, 230, 330, 250
    spx = lambda k: sx + 95 + k * 48
    o = head(W, H, f'Bi-color OLED screen → {a["name"]} on a Seeed XIAO ESP32S3',
             ['Four wires: GND to GND, VCC to 3V3, SCL to D5, SDA to D4. Found by itself on the next start.',
              'LoRa board on top? Still solder to the XIAO (the lower board): the LoRa board\'s own hole above D4 is RF-SW, not D4.'])
    module(o, sx, sy, sw, sh, [c[0] for c in sd], spx, *a['xiao'])
    # board
    o.append(f'<rect x="{xb}" y="{yb}" width="{wb}" height="{hb}" rx="18" fill="#141a22" stroke="#3a4a5c" stroke-width="3"/>')
    o.append(f'<rect x="{xb + wb / 2 - 45}" y="{yb - 22}" width="90" height="50" rx="12" fill="#9aa4ae" stroke="#5f6b78" stroke-width="3"/>')
    o.append(f'<text x="{xb + wb / 2}" y="{yb + 9}" fill="#2a2f36" font-size="13" font-weight="700" text-anchor="middle">USB-C</text>')
    o.append(f'<rect x="{xb + wb / 2 - 50}" y="{yb + 160}" width="100" height="150" rx="6" fill="#b9c0c8" stroke="#7d8793" stroke-width="3"/>')
    o.append(f'<text x="{xb + wb / 2}" y="{yb + 230}" fill="#2a2f36" font-size="17" font-weight="700" text-anchor="middle">XIAO</text>')
    o.append(f'<text x="{xb + wb / 2}" y="{yb + 252}" fill="#2a2f36" font-size="15" font-weight="700" text-anchor="middle">ESP32S3</text>')
    o.append(f'<text x="{xb + wb / 2}" y="{yb + hb - 22}" fill="#6b7d90" font-size="13" text-anchor="middle">the XIAO itself, top side, USB-C up</text>')
    used = {(c[3], c[4]): c[2] for c in sd}
    for side, names, x, tx, anc in (('L', L, lx, lx + 22, 'start'), ('R', R, rx, rx - 22, 'end')):
        for i, n in enumerate(names):
            col = used.get((side, i)); y = rowy(i)
            if col:
                o.append(f'<circle cx="{x}" cy="{y}" r="12" fill="{col}" stroke="{col}" stroke-width="3"/>')
                o.append(f'<text x="{tx}" y="{y + 5}" fill="#fff" font-size="15" font-weight="700" text-anchor="{anc}">{n}</text>')
            else:
                o.append(f'<circle cx="{x}" cy="{y}" r="9" fill="#0b0f14" stroke="#6b7d90" stroke-width="3"/>')
                o.append(f'<text x="{tx}" y="{y + 5}" fill="#6b7d90" font-size="13" text-anchor="{anc}">{n}</text>')
    # wires: screen header (top of the module) -> board
    for k, (lab, pin, col, side, idx) in enumerate(sd):
        x1, y1 = spx(k), sy + 14
        y2 = rowy(idx)
        top = sy - 30 - k * 14
        if side == 'L':     # down past the screen's right edge, then in from the left to D4 / D5
            vx = xb - 120 - (k - 2) * 22
            o.append(f'<path d="M{x1},{y1} L{x1},{top} L{vx},{top} L{vx},{y2} L{lx - 12},{y2}" fill="none" stroke="{col}" stroke-width="6" stroke-linecap="round" stroke-linejoin="round"/>')
        else:
            ox = xb + wb + 50 + k * 26
            o.append(f'<path d="M{x1},{y1} L{x1},{top} L{ox},{top} L{ox},{y2} L{rx + 12},{y2}" fill="none" stroke="{col}" stroke-width="6" stroke-linecap="round" stroke-linejoin="round"/>')
    legend(o, 790, [(c[0], c[1], c[2]) for c in sd],
           ['Go by the names printed on YOUR screen (some bi-color boards read VCC · GND · SCL · SDA). Use 3V3, not 5V.',
            a['xnote'], f'The screen sleeps after 5 minutes: {a["xwake"]}.'])
    o.append('</svg>')
    return '\n'.join(o)


def svg_xiao_inline(app):
    """The screen straight onto D2-D5, seen from the XIAO's underside (that side becomes the front)."""
    a = APPS[app]
    W, H = 1200, 900
    o = head(W, H, f'OLED screen straight onto the XIAO ({a["name"]})',
             ['No wires: the four pins go on D2, D3, D4 and D5 of the XIAO itself, on its underside (the LoRa board covers the top).',
              'Switch "OLED screen" to Inline and VGA off BEFORE fitting it. VGA and this can\'t be used together.'])
    s = 21.5                                   # pixels per mm
    xb, yb, wb, hb = 330, 232, 17.8 * s, 21 * s
    o.append(f'<rect x="{xb}" y="{yb}" width="{wb}" height="{hb}" rx="18" fill="#141a22" stroke="#3a4a5c" stroke-width="3"/>')
    o.append(f'<rect x="{xb + wb / 2 - 105}" y="{yb - 32}" width="210" height="60" rx="14" fill="#5f6b78" stroke="#9aa4ae" stroke-width="3"/>')
    o.append(f'<text x="{xb + wb / 2}" y="{yb + 5}" fill="#fff" font-size="15" font-weight="700" text-anchor="middle">USB-C</text>')
    px, rowy = xb + wb - 1.28 * s, lambda i: yb + hb / 2 + (i - 3) * 2.54 * s
    L = ['D0', 'D1', 'D2', 'D3', 'D4', 'D5', 'D6']
    use = {2: ('GND', '#9aa4ae'), 3: ('VCC', '#ff5a5a'), 4: ('SCL', '#3aa0ff'), 5: ('SDA', '#4cd964')}
    # the screen: its pin edge on the D0-D6 side, the rest over the board
    cy = (rowy(2) + rowy(5)) / 2
    sx1 = px + 1.6 * s; sx0 = sx1 - 27.8 * s; sy0 = cy - 13.75 * s; sy1 = cy + 13.75 * s
    o.append(f'<rect x="{sx0}" y="{sy0}" width="{sx1 - sx0}" height="{sy1 - sy0}" rx="10" fill="#1d4f91" fill-opacity="0.72" stroke="#3a76c4" stroke-width="3"/>')
    gx0, gx1 = sx1 - 20.5 * s, sx1 - 5.5 * s
    o.append(f'<rect x="{gx0}" y="{sy0 + 18}" width="{gx1 - gx0}" height="{sy1 - sy0 - 36}" rx="6" fill="#05080c" stroke="#2b3440" stroke-width="3"/>')
    o.append(f'<rect x="{gx1 - 66}" y="{sy0 + 24}" width="60" height="{sy1 - sy0 - 48}" fill="#15130a"/>')
    for tx, t, c, fs in ((gx1 - 28, 'TidyOS Pro 12:45', '#ffd34d', 24), (gx0 + 170, 'TidyOS-xxxxxx', '#3aa0ff', 24), (gx0 + 90, 'http://10.1.1.250', '#3aa0ff', 24)):
        o.append(f'<text transform="translate({tx},{cy}) rotate(90)" fill="{c}" font-size="{fs}" font-family="monospace" text-anchor="middle">{t}</text>')
    o.append(f'<rect x="{xb}" y="{yb}" width="{wb}" height="{hb}" rx="18" fill="none" stroke="#8ea0b3" stroke-width="2" stroke-dasharray="8 7"/>')
    for i, n in enumerate(L):
        y = rowy(i)
        if i in use:
            lab, col = use[i]
            o.append(f'<circle cx="{px}" cy="{y}" r="14" fill="{col}" stroke="#fff" stroke-width="2"/>')
            o.append(f'<path d="M{px + 14},{y} L{sx1 + 60},{y}" stroke="{col}" stroke-width="5"/>')
            o.append(f'<text x="{sx1 + 74}" y="{y + 7}" fill="{col}" font-size="22" font-weight="700">{lab} on {n}</text>')
        else:
            o.append(f'<circle cx="{px}" cy="{y}" r="9" fill="#0b0f14" stroke="#8ea0b3" stroke-width="3"/>')
            o.append(f'<text x="{sx1 + 74}" y="{y + 6}" fill="#6b7d90" font-size="17">{n} (cut flush)</text>')
    o.append(f'<text x="{sx1 + 74}" y="{yb - 34}" fill="#cfd8e3" font-size="17" font-weight="700">Seen from UNDERNEATH,</text>')
    o.append(f'<text x="{sx1 + 74}" y="{yb - 10}" fill="#cfd8e3" font-size="17" font-weight="700">USB-C at the top</text>')
    for k, t in enumerate(['Goes by a screen that reads GND VCC SCL SDA. If yours reads VCC GND SCL SDA, it fits the same way: choose "Inline V" instead.',
                           'Check the order printed on the screen first: the wrong setting powers it backwards. The SD card and the LoRa radio still work.',
                           'Cut EVERY other pin flush (D0, D1, D6 and the whole other side) and keep a 2 mm insulating spacer under the screen, or its back can short on them.',
                           'D2 and D3 give the screen its power (about 20 mA). Dashed: the XIAO behind it.']):
        o.append(f'<text x="40" y="{812 + k * 23}" fill="#8ea0b3" font-size="16">{t}</text>')
    o.append('</svg>')
    return '\n'.join(o)


if __name__ == '__main__':
    out, app = sys.argv[1], sys.argv[2]
    kinds = sys.argv[3].split(',') if len(sys.argv) > 3 else ['esp32', 'esp32-inline', 'xiao']
    f = {'esp32': svg_esp32, 'esp32-inline': svg_esp32_inline, 'xiao': svg_xiao, 'xiao-inline': svg_xiao_inline}
    for k in kinds:
        p = f'{out}/oled-bicolor-{app}-{k}.svg'
        open(p, 'w').write(f[k](app))
        print(p)
