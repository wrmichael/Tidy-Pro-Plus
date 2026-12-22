#!/usr/bin/env python3
"""Build radio/channels.json for The Shelf from public directories.

Sources (keyless, descriptive UA):
  - Radio Browser (radio-browser.info): community directory, MP3 only,
    hidebroken + lastcheckok, most-clicked first.
  - SomaFM channels.json: every SomaFM channel, 128k MP3.
The output is the curated SD/GitHub list the Shelf downloads with
"Update Channels" (device then probes and prunes dead streams).
Categories are baked into each entry's "info" field; Indiana first.
"""
import json, re, sys, urllib.parse, urllib.request

UA = {"User-Agent": "TheShelf/1.22 (personal board; AC9HP) channels-builder"}
RB = "https://de1.api.radio-browser.info/json/stations/search"

# (info label, Radio Browser query params, quota)
QUERIES = [
    ("Indiana",      {"state": "Indiana", "state_exact": "true", "countrycode": "US"}, 90),
    ("News",         {"tag": "news", "language": "english"}, 50),
    ("Talk",         {"tag": "talk", "language": "english", "countrycode": "US"}, 40),
    ("Public Radio", {"tag": "public radio", "countrycode": "US"}, 50),
    ("NPR",          {"tag": "npr", "countrycode": "US"}, 40),
    ("Ham Radio",    {"tag": "amateur radio"}, 25),
    ("Shortwave",    {"tag": "shortwave"}, 25),
    ("Weather",      {"tag": "weather", "countrycode": "US"}, 20),
    ("Sports",       {"tag": "sports", "language": "english", "countrycode": "US"}, 35),
    ("Classical",    {"tag": "classical"}, 45),
    ("Jazz",         {"tag": "jazz"}, 45),
    ("Blues",        {"tag": "blues"}, 30),
    ("Rock",         {"tag": "rock", "language": "english"}, 50),
    ("Classic Rock", {"tag": "classic rock"}, 40),
    ("Metal",        {"tag": "metal"}, 30),
    ("Pop",          {"tag": "pop", "language": "english"}, 40),
    ("Top 40",       {"tag": "top 40", "countrycode": "US"}, 30),
    ("Country",      {"tag": "country", "countrycode": "US"}, 45),
    ("Oldies",       {"tag": "oldies", "countrycode": "US"}, 40),
    ("70s",          {"tag": "70s"}, 25),
    ("80s",          {"tag": "80s"}, 35),
    ("90s",          {"tag": "90s"}, 25),
    ("Dance",        {"tag": "dance"}, 35),
    ("Electronic",   {"tag": "electronic"}, 35),
    ("Ambient",      {"tag": "ambient"}, 30),
    ("Chill",        {"tag": "chillout"}, 25),
    ("Hip Hop",      {"tag": "hip hop", "countrycode": "US"}, 25),
    ("R&B Soul",     {"tag": "soul", "language": "english"}, 25),
    ("Reggae",       {"tag": "reggae"}, 20),
    ("Folk",         {"tag": "folk", "language": "english"}, 25),
    ("Bluegrass",    {"tag": "bluegrass"}, 20),
    ("Christian",    {"tag": "christian", "countrycode": "US"}, 35),
    ("Gospel",       {"tag": "gospel", "countrycode": "US"}, 20),
    ("Latin",        {"tag": "latin", "countrycode": "US"}, 25),
    ("World",        {"tag": "world music"}, 25),
    ("Comedy",       {"tag": "comedy", "language": "english"}, 15),
    ("Kids",         {"tag": "kids", "language": "english"}, 10),
    ("College",      {"tag": "college", "countrycode": "US"}, 25),
    ("BBC",          {"name": "BBC", "countrycode": "GB"}, 20),
    # Ham/SWL tags are nearly empty in Radio Browser; name searches work.
    ("Ham Radio",    {"name": "Amateur Radio"}, 10),
    ("Ham Radio",    {"name": "Ham Radio"}, 10),
    ("Shortwave",    {"name": "WBCQ"}, 5),
    ("Shortwave",    {"name": "WTWW"}, 5),
    ("Shortwave",    {"name": "WRMI"}, 5),
    ("Shortwave",    {"name": "WWCR"}, 5),
    ("Shortwave",    {"name": "Voice of America"}, 10),
]

def get(url):
    req = urllib.request.Request(url, headers=UA)
    with urllib.request.urlopen(req, timeout=30) as r:
        return json.load(r)

def clean(name):
    name = re.sub(r"\s+", " ", name).strip(" -|")
    return name[:64]

def ok_stream(url):
    if not url.startswith("http"):
        return False
    low = url.lower().split("?")[0]
    return not low.endswith((".m3u8", ".pls", ".m3u", ".aac", ".ogg", ".opus"))

def main(out_path):
    seen_url, seen_name, out = set(), set(), []
    def add(name, url, info):
        name, url = clean(name), url.strip()
        if not name or not ok_stream(url) or url in seen_url:
            return False
        key = (name.lower(), info)
        if key in seen_name:
            return False
        seen_url.add(url); seen_name.add(key)
        out.append({"name": name, "url": url, "info": info})
        return True

    # Hand-picked anchors first (already proven on the device).
    add("BBC World Service", "https://stream.live.vc.bbcmedia.co.uk/bbc_world_service", "News")
    add("NOAA Weather KEC74 Indianapolis", "http://wxradio.dyndns.org:8000/kec74indianapolis", "Weather")

    for label, params, quota in QUERIES:
        q = {"limit": quota * 3, "order": "clickcount", "reverse": "true",
             "hidebroken": "true", "codec": "MP3", "bitrateMin": 32, "bitrateMax": 256}
        q.update(params)
        try:
            rows = get(RB + "?" + urllib.parse.urlencode(q))
        except Exception as e:
            print(f"{label}: FETCH FAILED {e}", file=sys.stderr); continue
        n = 0
        for st in rows:
            if n >= quota:
                break
            if not st.get("lastcheckok"):
                continue
            if add(st.get("name", ""), st.get("url_resolved") or st.get("url", ""), label):
                n += 1
        print(f"{label}: +{n}")

    # Every SomaFM channel (128k MP3 direct streams).
    try:
        soma = get("https://somafm.com/channels.json")["channels"]
        n = 0
        for ch in soma:
            if add("SomaFM " + ch["title"],
                   f"https://ice1.somafm.com/{ch['id']}-128-mp3", "SomaFM"):
                n += 1
        print(f"SomaFM: +{n}")
    except Exception as e:
        print(f"SomaFM: FETCH FAILED {e}", file=sys.stderr)

    with open(out_path, "w") as f:
        json.dump(out, f, indent=1, ensure_ascii=False)
        f.write("\n")
    from collections import Counter
    print(f"TOTAL {len(out)} -> {out_path}")
    print(Counter(c["info"] for c in out))

if __name__ == "__main__":
    main(sys.argv[1] if len(sys.argv) > 1 else "radio/channels.json")
