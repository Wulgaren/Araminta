# Wavetables

`analog.wav`, `digital.wav` and `prism.wav` are the factory ANALOG, DIGITAL and PRISM tables of the
WAVETABLE engine (WAVE 2..4). Each is 16 frames x 1024 samples, mono 16-bit, frame-major. They were
made for Araminta and uploaded to the user slots USR1..USR3 before 5.0; `tools/gen_wavetables.py`
now builds them into the firmware. Licence: GPL-3.0-only, like the rest of the repository.
