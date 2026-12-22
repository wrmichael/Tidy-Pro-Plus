#!/usr/bin/env python3
"""Generate tiny public-domain classical MIDI loops for The Shelf games.
Own simple arrangements (melody + bass/harmony) of PD compositions.
SMF format 1, 480 tpq. Device synth: 24 voices, prog>=40 sustained."""
import os, struct
OUT=os.path.join(os.path.dirname(__file__),"games","music")
os.makedirs(OUT,exist_ok=True)
TPQ=480
NAMES={'C':0,'C#':1,'Db':1,'D':2,'D#':3,'Eb':3,'E':4,'F':5,'F#':6,'G':7,'G#':8,'Ab':8,'A':9,'A#':10,'Bb':10,'B':11}
def n(s):
    if s=='-': return None
    if s[-1].isdigit(): name,octv=s[:-1],int(s[-1])
    else: name,octv=s,4
    return NAMES[name]+12*(octv+1)
def vlq(v):
    b=[v&0x7f]; v>>=7
    while v: b.insert(0,0x80|(v&0x7f)); v>>=7
    return bytes(b)
def track(events):
    # events: (tick, bytes)
    events=sorted(events,key=lambda e:e[0])
    out=b''; last=0
    for tick,data in events:
        out+=vlq(tick-last)+data; last=tick
    out+=vlq(0)+b'\xff\x2f\x00'
    return b'MTrk'+struct.pack('>I',len(out))+out
def seq(notes, ch, vel=90, start=0):
    """notes: list of (note_or_list_or_None, beats)"""
    ev=[]; t=start
    for note,beats in notes:
        dur=int(beats*TPQ)
        if note is not None and note != '-':
            ns=note if isinstance(note,(list,tuple)) else [note]
            for x in ns:
                m=n(x) if isinstance(x,str) else x
                ev.append((t,bytes([0x90|ch,m,vel])))
                ev.append((t+dur-20,bytes([0x80|ch,m,0])))
        t+=dur
    return ev,t
def write(fname,title,bpm,tracks):
    # tracks: list of (prog, channel, vel, notes) ; notes as seq format
    tr=[track([(0,b'\xff\x03'+vlq(len(title))+title.encode()),
               (0,b'\xff\x51\x03'+int(60000000/bpm).to_bytes(3,'big')),
               (0,b'\xff\x58\x04\x04\x02\x18\x08')])]
    for prog,ch,vel,notes in tracks:
        ev,_=seq(notes,ch,vel)
        ev.insert(0,(0,bytes([0xC0|ch,prog])))
        ev.insert(0,(0,bytes([0xB0|ch,7,100])))
        tr.append(track(ev))
    data=b'MThd'+struct.pack('>IHHH',6,1,len(tr),TPQ)+b''.join(tr)
    open(os.path.join(OUT,fname),'wb').write(data)
    print(fname,len(data))

def rep(notes,times): return notes*times
def bassline(roots,beats=1):
    out=[]
    for r in roots: out.append((r,beats))
    return out

# Ode to Joy (Beethoven) - melody x2, bass
ode=[("E4",1),("E4",1),("F4",1),("G4",1),("G4",1),("F4",1),("E4",1),("D4",1),
("C4",1),("C4",1),("D4",1),("E4",1),("E4",1.5),("D4",.5),("D4",2),
("E4",1),("E4",1),("F4",1),("G4",1),("G4",1),("F4",1),("E4",1),("D4",1),
("C4",1),("C4",1),("D4",1),("E4",1),("D4",1.5),("C4",.5),("C4",2)]
ode_b=bassline(["C3","G2","C3","G2","C3","G2","C3","G2"]*4,2)[:16]
write("ode-to-joy.mid","Ode to Joy - Beethoven",112,[(0,0,95,ode*2),(32,1,70,ode_b*2)])

# Fur Elise opening (Beethoven), looped phrase
fe=[]
phrase=[("E5",.5),("D#5",.5),("E5",.5),("D#5",.5),("E5",.5),("B4",.5),("D5",.5),("C5",.5),
("A4",1),("-",.5),("C4",.5),("E4",.5),("A4",.5),("B4",1),("-",.5),("E4",.5),("G#4",.5),("B4",.5),
("C5",1),("-",.5),("E4",.5),("E5",.5),("D#5",.5),("E5",.5),("D#5",.5),("E5",.5),("B4",.5),("D5",.5),("C5",.5),
("A4",1),("-",.5),("C4",.5),("E4",.5),("A4",.5),("B4",1),("-",.5),("E4",.5),("C5",.5),("B4",.5),("A4",2)]
write("fur-elise.mid","Fur Elise - Beethoven",132,[(0,0,92,phrase*2)])

# Canon in D (Pachelbel): chord arpeggios D A B F# G D G A, 2 cycles w/ melody top notes
canon_chords=[["D3","F#3","A3","D4"],["A2","E3","A3","C#4"],["B2","F#3","B3","D4"],["F#2","C#3","F#3","A3"],
["G2","D3","G3","B3"],["D3","F#3","A3","D4"],["G2","D3","G3","B3"],["A2","E3","A3","C#4"]]
canon=[]
for c in canon_chords*4:
    for x in c: canon.append((x,.5))
    for x in reversed(c): canon.append((x,.5))
write("canon-in-d.mid","Canon in D - Pachelbel",100,[(46,0,80,canon)])

# Moonlight Sonata 1st mvt arpeggios (Beethoven) C#m etc
moon_chords=[["G#3","C#4","E4"],["G#3","C#4","E4"],["A3","C#4","E4"],["G#3","B#3" if False else "C4","E4"],
["G#3","C#4","E4"],["F#3","A3","C#4"],["G#3","B3","D#4"],["G#3","C#4","E4"]]
moon=[]
for c in moon_chords*4:
    for _ in range(4):
        for x in c: moon.append((x,1/3))
write("moonlight.mid","Moonlight Sonata - Beethoven",66,[(0,0,72,moon)])

# Gymnopedie No.1 (Satie): alternating Gmaj7/Dmaj7 chords + sparse melody
gym=[]
for i in range(8):
    gym.append((["G3","B3","F#4"] if i%2==0 else ["D3","A3","C#4"],3))
gym_mel=[("-",3),("F#4",2),("A4",1),("G4",3),("C#5",2),("B4",1),("A4",3),("-",3),
("-",3),("F#4",2),("A4",1),("G4",3),("E4",3),("D4",3),("-",3)]
# pad melody to 24 beats
write("gymnopedie.mid","Gymnopedie No 1 - Satie",72,[(0,0,66,gym*1),(40,1,78,gym_mel)])

# Turkish March (Mozart) riff
tm=[("B4",.5),("A4",.5),("G#4",.5),("A4",.5),("C5",1),("-",.5),("D5",.5),("C5",.5),("B4",.5),("C5",.5),("E5",1),
("-",.5),("F5",.5),("E5",.5),("D#5",.5),("E5",.5),("B5",.5),("A5",.5),("G#5",.5),("A5",.5),("B5",.5),("A5",.5),("G#5",.5),("A5",.5),
("E5",1),("C5",1),("A4",2)]
tm_b=bassline(["A2","E3","A2","E3","A2","E3","A2","E3"],2)
write("turkish-march.mid","Turkish March - Mozart",126,[(0,0,90,tm*2),(32,1,68,tm_b*2)])

# Greensleeves (traditional)
gs=[("A4",1),("C5",2),("D5",1),("E5",1.5),("F5",.5),("E5",1),("D5",2),("B4",1),("G4",1.5),("A4",.5),("B4",1),("C5",2),("A4",1),
("A4",1.5),("G#4",.5),("A4",1),("B4",2),("G#4",1),("E4",3)]
write("greensleeves.mid","Greensleeves - Traditional",96,[(24,0,88,gs*2)])

# Minuet in G (Bach/Petzold)
mg=[("D5",1),("G4",.5),("A4",.5),("B4",.5),("C5",.5),("D5",1),("G4",1),("G4",1),
("E5",1),("C5",.5),("D5",.5),("E5",.5),("F#5",.5),("G5",1),("G4",1),("G4",1),
("C5",1),("D5",.5),("C5",.5),("B4",.5),("A4",.5),("B4",1),("C5",.5),("B4",.5),("A4",.5),("B4",.5),("A4",2)]
mg_b=bassline(["G2","D3","G2","D3","C3","G2","D3","G2"],2)[:8]
write("minuet-in-g.mid","Minuet in G - Bach",116,[(6,0,90,mg*2),(32,1,66,mg_b*2)])

# Eine kleine Nachtmusik (Mozart) opening
ek=[("G4",1),("D5",.5),("G4",.5),("D5",.5),("G4",.5),("B4",.5),("D5",1.5),("-",.5),
("C5",1),("A4",.5),("C5",.5),("A4",.5),("F#4",.5),("D4",1),("G4",2)]
write("eine-kleine.mid","Eine kleine Nachtmusik - Mozart",138,[(40,0,92,ek*3)])

# Spring (Vivaldi) riff simplified
sp=[("E5",1),("B4",.5),("G#4",.5),("B4",1),("E5",2),("D#5",1),("B4",.5),("G#4",.5),("B4",1),("E5",2),
("F#5",1),("E5",.5),("D#5",.5),("E5",1),("B4",2),("G#4",2)]
write("spring-vivaldi.mid","Spring - Vivaldi",120,[(40,0,90,sp*2)])

files=sorted(f for f in os.listdir(OUT) if f.endswith('.mid'))
open(os.path.join(OUT,"index.txt"),"w").write("\n".join(files)+"\n")
open(os.path.join(OUT,"README.md"),"w").write(
"# Games music\n\nTiny classical MIDI loops for The Shelf games, downloaded to SD `/Games/music/`\n"
"(like visualizers/ and radio/). Public-domain compositions, simple arrangements\n"
"generated by tools/make_games_midis.py; played by the on-device MIDI synth.\n\n"
+"\n".join("- "+f for f in files)+"\n")
print("index:",files)
