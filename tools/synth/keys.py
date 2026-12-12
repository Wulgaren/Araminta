"""Resonant bank with hammer and air excitation. Run directly to play the two phrases."""
from pathlib import Path
import json
import wave
import numpy as np

HERE=Path(__file__).resolve().parent
FS=44100
PHRASES={'Piano': [48,55,60,64,67,60], 'Flute': [72,76,79,77,74,72]}
VELOCITY=[100,80,95,87,108,95]
PIANO_MS=[0,3,7,12,18,26,38,53,75,100,130,165,200,245,290,340,390,440,490,540,590,625,660,700,745,750]
FLUTE_MS=[0,5,11,19,28,38,49,61,75]+list(range(90,951,20))+[400]
FLUTE_MS.sort()
NOISE_BANDS=[0,500,1300,3000,6000,10000]

def tone(bank,instrument,note,hold,velocity,seed):
    """Excite the nearest tuned body. Velocity affects the level and the decay starts at key up."""
    piano=instrument=='Piano'
    root=min(map(int,bank[instrument]),key=lambda k:abs(k-note))
    body=bank[instrument][str(root)]
    speed=np.floor(256*2**((note-root)/12))/256
    real=np.arange(round((hold+.25)*FS))/FS
    t=real*speed
    grid=np.array(PIANO_MS if piano else FLUTE_MS)*.001
    age=np.minimum(t,grid[-1]) if piano else np.where(t<.95,t,.4+(t-.95)%.55)
    sound=np.zeros_like(t)
    for hz,level,phase in body['modes']:
        if hz*speed>18500:
            continue
        envelope=np.interp(age,grid,np.asarray(level)**2)
        shift=np.interp(age,grid,np.array(phase)*.025)
        if not piano:
            cycles=np.maximum(0,np.floor((t-.4)/.55))
            shift+=cycles*(np.interp(.95,grid,phase)-np.interp(.4,grid,phase))*.025
        sound+=envelope*np.cos(2*np.pi*t*hz+shift)
    rng=np.random.default_rng(seed)
    for lo,hi,power in zip(NOISE_BANDS,NOISE_BANDS[1:],body['noise']):
        # White air and hammer noise through band-pass filters.
        z=rng.standard_normal(len(t))
        bins=np.fft.rfftfreq(len(z),1/FS)
        shaped=np.fft.irfft(np.fft.rfft(z)*((bins>lo*speed)&(bins<hi*speed)),len(z))
        sound+=shaped/max(shaped.std(),.001)*np.interp(age,grid,np.asarray(power)**2)
    tau=(.0348 if piano else .0169)
    return sound*np.exp(-np.maximum(real-hold,0)/tau)*velocity/100

def phrase(instrument,bank):
    mixed=np.zeros(4*FS)
    for index,key in enumerate(PHRASES[instrument]):
        start=int(np.floor((.125+index*.5)*FS/32)+1)*32
        y=tone(bank,instrument,key,1 if index==5 else .4375,VELOCITY[index],index)
        mixed[start:start+len(y)]+=y
    mixed*=min(4200/np.std(mixed),28500/max(abs(mixed)))
    return np.rint(mixed).astype('<i2')

if __name__=='__main__':
    data=json.loads((HERE/'voices.json').read_text())
    for name in PHRASES:
        y=phrase(name,data)
        with wave.open(str(HERE/(name+'-Model.wav')),'wb') as out:
            out.setparams((2,2,FS,0,'NONE','NONE'))
            out.writeframes(np.repeat(y,2).tobytes())
        print(name,'peak',max(abs(y)),'rms',round(y.std()))
