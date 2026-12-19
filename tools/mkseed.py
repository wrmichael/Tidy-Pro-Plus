#!/usr/bin/env python3
"""Turns tools/seed/<Folder>/<file> into source/TidyOSPro/seed_files.h: the files TidyOS puts in the
board's internal storage the first time it starts (a few songs, a picture). Run after changing them:
    python3 tools/mkseed.py
Keep "Folder/name" to 30 characters or fewer (the flash allows 31 with its leading slash)."""
import os, sys
root = os.path.join(os.path.dirname(__file__), 'seed')
out = ['// Made by tools/mkseed.py from tools/seed/ - do not edit by hand.', '#pragma once', '#include <stdint.h>', '']
table = []; k = 0
for folder in sorted(os.listdir(root)):
    for name in sorted(os.listdir(os.path.join(root, folder))):
        rel = folder + '/' + name
        if len(rel) > 30: sys.exit('name too long for the flash: ' + rel)
        d = open(os.path.join(root, folder, name), 'rb').read()
        out.append('static const uint8_t SEED_%d[] = {' % k)
        for i in range(0, len(d), 24): out.append('  ' + ','.join(str(b) for b in d[i:i + 24]) + ',')
        out.append('};')
        table.append('  { "%s", "%s", SEED_%d, %d },' % (folder, name, k, len(d))); k += 1
out += ['', 'struct SeedFile { const char * folder; const char * name; const uint8_t * data; uint32_t size; };',
        'static const SeedFile SEED_FILES[] = {'] + table + ['};', '']
open(os.path.join(os.path.dirname(__file__), '..', 'source', 'TidyOSPro', 'seed_files.h'), 'w').write('\n'.join(out))
print(k, 'files')
