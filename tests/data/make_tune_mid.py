#!/usr/bin/env python3
"""Writes tune.mid: a Standard MIDI File (type 1, 4 tracks, 120 bpm) with
piano chords (C, Am, F, G), a bass line and drums on General MIDI channel
10. One bar by default: 2 s of notes, so the app plays 3 s (with its 1 s
release tail).

    python3 tests/data/make_tune_mid.py tests/data/tune.mid [bars]
"""
import struct, sys
def vlq(n):
    b=[n&0x7f]; n>>=7
    while n: b.insert(0,(n&0x7f)|0x80); n>>=7
    return bytes(b)
def track(events):
    # events: list of (abs_tick, bytes)
    events.sort(key=lambda e:e[0]); out=b""; t=0
    for tick,data in events:
        out+=vlq(tick-t)+data; t=tick
    out+=vlq(0)+b"\xff\x2f\x00"
    return b"MTrk"+struct.pack(">I",len(out))+out
TPB=480; bars=int(sys.argv[2]) if len(sys.argv)>2 else 8
tempo=[(0,b"\xff\x51\x03"+struct.pack(">I",500000)[1:])]
piano=[(0,b"\xc0\x00"),(0,b"\xb0\x07\x64")]
chords=[(60,64,67),(57,60,64),(53,57,60),(55,59,62)]
for bar in range(bars):
    ch=chords[bar%4]
    for beat in range(4):
        t=(bar*4+beat)*TPB
        for k in ch: piano+= [(t,bytes([0x90,k,80])),(t+TPB-10,bytes([0x80,k,0]))]
bass=[(0,b"\xc1\x21")]
for bar in range(bars):
    root=chords[bar%4][0]-24
    for beat in range(0,4,2):
        t=(bar*4+beat)*TPB; bass+=[(t,bytes([0x91,root,100])),(t+2*TPB-20,bytes([0x81,root,0]))]
drums=[]
for i in range(bars*8):
    t=i*TPB//2
    drums+=[(t,bytes([0x99,42,70])),(t+60,bytes([0x89,42,0]))]
    if i%4==0: drums+=[(t,bytes([0x99,36,110])),(t+60,bytes([0x89,36,0]))]
    if i%4==2: drums+=[(t,bytes([0x99,38,100])),(t+60,bytes([0x89,38,0]))]
data=b"MThd"+struct.pack(">IHHH",6,1,4,TPB)+track(tempo)+track(piano)+track(bass)+track(drums)
open(sys.argv[1],"wb").write(data)
