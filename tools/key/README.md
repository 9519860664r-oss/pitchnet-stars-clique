# How PitchNet Key learned the keys

The network in `Source/KeyPlugin/KeyNet.cpp` hears which notes sound (not the
sound itself) and names the key. These scripts made its weights. They need
Python with PyTorch, NumPy and an NVIDIA card. The recordings are not here.

1. `fe.py` turns sound into notes over time, as `KeyDetector.cpp` does.
2. `real.py loops` reads labelled loops: `index.json` holds
   `[name, [root, minor], file of 16-bit mono samples at 11025 Hz]` rows.
   `real.py tracks` reads whole tracks without labels, listed in `tracks.txt`
   under the folder in `KEY_TRACKS`.
3. `synth.py` plays MIDI files whose key is known with made-up instruments.
4. `train.py` trains two networks: the second also learns from the whole
   tracks as the first one names them, and from pieces that change key.
5. `export.py Source/KeyPlugin/KeyNetWeights.cpp a.pt b.pt` writes both.

`check.py 6000 0 g` trains with a fifth of the loop folders held out and
scores them. `changes.py 0,2` measures what a key change should cost
(`kChangePrice` and `kClosePrice` in `KeyDetector.cpp`).
