"""Tenor audition. Run with Python 3 and NumPy from this directory. The only input is tenor.json."""
import wave
from pathlib import Path
import json
import numpy as np

FS = 44100
TIMES = [0,.012,.026,.041,.060,.085,.115,.15,.21,.30,.42,.55,.69,.78,.88,.94]
PATCH = json.loads(Path(__file__).with_name('tenor.json').read_text())
RNG = np.random.default_rng(855)

def tenor(note, velocity, duration, solo=False, start_pitch=None, joined=False):
    """Drive the bore harmonics and breath from one pressure contour."""
    zone = 0 if note <= 52 else 1 if note <= 64 else 2
    root = 46 + 12*zone
    params = PATCH[str(root)]
    ratio = 2 ** ((note - root) / 12)
    if not solo:
        ratio = np.floor(256*ratio)/256
    t = np.arange(round((duration + (.024 if joined else .24))*FS))/FS
    age = t * ratio
    if start_pitch is not None:
        age += .25
    age = np.where(age >= .94, .42 + (age-.42) % .52, age)
    volume = velocity / 100
    pressure = np.minimum(1,t/(.014 if start_pitch is not None else .004))
    pressure *= np.exp(-np.maximum(t-duration,0)/(.006 if joined else .017))
    cents = np.interp(age,TIMES,params["cents"])
    if solo:
        vibrato = np.clip((t-.18)/.42,0,1)*np.sin(2*np.pi*(5.07*t+.055*np.sin(6*t)))
        cents += 15*vibrato + 3*np.sin(11*t)
        if start_pitch is None:
            cents -= (26+16*volume)*np.exp(-t/.037)
        else:
            cents += (start_pitch-note)*100*np.exp(-t/.009)
        pressure *= 1+.035*vibrato+.045*np.sin(2*np.pi*t*1.25)
    phase = (2*np.pi/FS)*np.cumsum(ratio*440*2**((root-69+cents/100)/12))
    gain = 10.**(-np.asarray(params["half_db_down"],float)/40)
    offsets = np.array(params["phase"])*np.pi/127
    y = np.zeros_like(t)
    for h in range(1,33):
        if h*440*2**((note-69)/12) >= 15000:
            break
        tone = np.interp(age,TIMES,gain[:,h-1])
        if solo:
            tone *= np.clip(volume*pressure,.05,1.3)**(.65*np.log2(h))
        y += tone*np.cos(h*phase+offsets[h-1])
    air = RNG.standard_normal(len(y))
    f = np.fft.rfftfreq(len(y),1/FS)
    color = np.interp(f,[0,320,900,1700,3500,6500,10500,14500],[0,.2,.6,1.4,1,.6,.18,0])
    air = np.fft.irfft(np.fft.rfft(air)*color,len(y))
    breath = np.interp(age,TIMES,params['air'])/2400
    if solo:
        breath += .016*np.exp(-t/.043) + .008*np.exp(-abs(t-duration)/.018)
    pressure[-80:] *= np.linspace(1,0,80)
    return (y+air*breath)*volume*pressure

def phrase(events,seconds,solo=False):
    y = np.zeros(seconds*FS)
    for i,(start,length,n,v) in enumerate(events):
        prev = events[i-1] if i else None
        legato = solo and prev and prev[0]+prev[1]>=start
        nxt = events[i+1][0] if i+1<len(events) else seconds*1000
        joined = solo and start+length>=nxt
        x = tenor(n,v,(nxt-start if joined else length)/1000,solo,prev[2] if legato else None,joined)
        j = round(start*FS/1000)
        y[j:j+len(x)] += x
    y[-4096:] *= np.linspace(1,0,4096)
    return y*min(4200/np.std(y),28700/max(abs(y)))

def write(name,sound):
    with wave.open(str(Path(__file__).with_name(name+'.wav')),'wb') as f:
        f.setparams((1,2,FS,0,'NONE','NONE'))
        f.writeframes(np.rint(sound).astype('<i2').tobytes())

if __name__ == '__main__':
    notes = [(125+500*j,437.5 if j<5 else 1000,n,v) for j,(n,v) in
             enumerate(zip([53,57,60,63,60,53],[100,80,95,87,108,95]))]
    write('Sax-Model',phrase(notes,4))
    solo = [(100,420,53,79),(495,210,56,86),(690,815,58,98),(1610,280,60,74),
            (1870,195,61,83),(2050,230,60,87),(2265,915,58,100),(3490,145,53,78),
            (3650,185,56,88),(3850,250,58,105),(4075,330,61,109),(4390,830,65,112),
            (5330,410,63,83),(5710,200,61,90),(5900,205,60,88),(6080,1450,58,95)]
    write('Tenor-Model-Solo',phrase(solo,8,True))

