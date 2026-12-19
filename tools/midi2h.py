#!/usr/bin/env python3
"""TidyOS Pro (ESP32-P4): build source/TidyOSPro/midi_songs.h from docs/p4-songs/*.mid.

Each song's title and composer come from its MIDI text event ("Title - Composer - ..."), otherwise from the file
name ("NN - Title.mid"). Titles are stored in Latin-1, the character set of TidyOS's fonts.
    python3 tools/midi2h.py
"""
import glob, os, re

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
SRC = os.path.join(ROOT, 'docs', 'p4-songs')
OUT = os.path.join(ROOT, 'source', 'TidyOSPro', 'midi_songs.h')


def cstr(s):
    b = s.encode('latin-1', 'replace')
    out = ''
    for i, c in enumerate(b):
        if 32 <= c < 127 and c not in (34, 92):
            out += chr(c)
        else:
            out += '\\%03o' % c          # octal escapes: no trouble with a following hex digit
    return '"' + out + '"'


def main():
    files = sorted(glob.glob(os.path.join(SRC, '*.mid')))
    lines = ['// TidyOS Pro (ESP32-P4) - songs built into the firmware for the Speaker app (from Sammy the Snake 3D).',
             '// Made by tools/midi2h.py from docs/p4-songs/*.mid - add or change songs there, then run it again.',
             '#pragma once', '#include <stdint.h>', '',
             'struct BuiltinSong { const char * title; const char * by; const uint8_t * data; uint32_t len; };', '']
    table = []
    for i, p in enumerate(files):
        d = open(p, 'rb').read()
        if d[:4] != b'MThd':
            raise SystemExit(p + ' is not a MIDI file')
        m = re.search(rb'\xff\x01.([^\xff]+?) - ([^\xff]+?) - ', d)
        if m:
            title, by = m.group(1).decode('utf-8', 'replace'), m.group(2).decode('utf-8', 'replace')
        else:
            title, by = re.sub(r'^\d+ - ', '', os.path.basename(p)[:-4]), ''
        lines.append('static const uint8_t SONG%d[%d] = {' % (i, len(d)))
        for k in range(0, len(d), 24):
            lines.append('  ' + ','.join(str(x) for x in d[k:k + 24]) + ',')
        lines.append('};')
        table.append('  { %s, %s, SONG%d, %d },' % (cstr(title), cstr(by), i, len(d)))
        print('%2d  %-36s %-26s %5d bytes' % (i + 1, title, by, len(d)))
    lines += ['', 'static const BuiltinSong BUILTIN_SONGS[] = {'] + table + ['};',
              'static const int BUILTIN_SONG_COUNT = %d;' % len(files), '']
    open(OUT, 'w').write('\n'.join(lines))
    print('%d songs -> %s' % (len(files), os.path.relpath(OUT, ROOT)))


if __name__ == '__main__':
    main()
