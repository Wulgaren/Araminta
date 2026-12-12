"""Generate eight CR-78-style voices from oscillators and filtered noise."""
from pathlib import Path
import json
import wave
import numpy as np

ROOT = Path(__file__).parent
FS = 44100
MODELS = json.loads((ROOT/'parameters.json').read_text())
SEEDS = {1:174, 3:127, 4:171}

def strike(j, seed=None):
    """Render one lane for half a second at 44.1 kHz."""
    t = np.arange(FS//2)
    y = np.zeros(len(t))
    modes, noise = MODELS[j]
    if modes:
        hz, knots, levels = modes
        phases = np.outer(np.array(hz), t*2*np.pi/FS)
        for wavelet, amps in zip(np.vstack([np.cos(phases), np.sin(phases)]), levels):
            y += wavelet * np.interp(t, knots, [0,*amps,0])
    if noise:
        poles, knots, levels = noise
        rng = np.random.default_rng(SEEDS[j] if seed is None else seed)
        # Excite an all-pole resonator at 22.05 kHz. Interpolate the output to the mix rate.
        kernel = np.fft.irfft(1/np.fft.rfft(np.r_[1., -np.array(poles)], 512))
        kernel /= np.linalg.norm(kernel)
        hiss = np.convolve(rng.standard_normal(len(t)//2+511),kernel,mode='valid')
        hiss *= np.interp(t[1::2],knots,[0,*levels,0])
        y += np.interp(t,t[1::2],hiss)
    return y

def play(hits):
    """Audition one pass of the eight lanes, then two bars at 120 BPM."""
    masks = [9,0,8,4,10,64,9,8,129,8,32,4,10,0,16,0]
    y = np.zeros(FS*8)
    for k,hit in enumerate(hits):
        y[k*FS//2:(k+1)*FS//2] = hit
        for i,mask in enumerate(masks*2):
            if mask & (1<<k):
                p = 4*FS+i*FS//8
                n = min(len(hit),len(y)-p)
                y[p:p+n] += hit[:n]*(.70 if k==3 else 1.05)
    y[-441:] *= np.linspace(1,0,441)
    return y

def save(name,y):
    with wave.open(str(ROOT/name),'wb') as f:
        f.setparams((1,2,FS,0,'NONE','NONE'))
        f.writeframes(np.rint(y*30000/np.max(abs(y))).astype('<i2').tobytes())

if __name__ == '__main__':
    save('CR78-Model.wav',play([strike(i) for i in range(8)]))
