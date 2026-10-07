# Restoring textures and audio

The PC release ships heavily compressed assets (measured, see `docs/how-it-works.md` section 15):
textures are DXT-compressed at 64-256 px, voices are 16 kHz WAV (nothing above 8 kHz), sound
effects are 4-bit Xbox ADPCM at 16 kHz, music is Bink audio lowpassed at ~16 kHz.

Nothing can bring back detail that was thrown away, but restoration models are trained to *invent
plausible* detail, and for game assets that is usually a large improvement. These scripts do
everything around the model (extraction, the format traps, putting the results back); the model
itself runs on your PC, ideally with a GPU.

## Textures

```
[Textures] Dump=1 in ptlefix.ini, then play the areas you want (each texture is written once)

python textures.py prepare  "Game/textures/dump"  work
python textures.py upscale  work --scale 4 --cmd "realesrgan-ncnn-vulkan -i {in} -o {out} -s 4 -n realesrgan-x4plus"
python textures.py install  work "Game/textures/replace" --final-scale 2
```

`{in}`/`{out}` are folders of PNGs; any upscaler with a folder mode works:

* **Real-ESRGAN** (ncnn-vulkan build: one exe, any GPU) is the easy start.
* **chaiNNer** (GUI, node graphs) runs most community models, including ones trained for game
  textures and for removing DXT/BC block artefacts (often 1x "cleanup" models: run one of those
  first, then an upscaler). **OpenModelDB** (openmodeldb.info) is the catalogue.
* `--builtin` resizes with Lanczos instead, to test the pipeline.

What the script handles for you: tiling textures are padded with wrapped copies of their own edges
before upscaling and cropped after (no seams); alpha is upscaled separately and re-thresholded if
it was a cut-out; output names start with the texture's hash, which is all ptlefix needs.

Memory: the game is a 32-bit program. ptlefix compresses PNG replacements to DXT when loading
(`[Textures] Compress=1`) and frees them with the original texture, but a 4x pack of every texture
is still large. `--final-scale 2` (upscale 4x, keep 2x) is a good balance; `--max-size` caps the
largest side (default 2048).

## Audio

```
python audio.py extract  "Game/data"  work  [--sfx extracted/Samples]
python audio.py restore  work --cmd "<tool> {in} {out}"
python audio.py install  work "Game/mods/data"
```

* **Voices** (the most audible gain): speech enhancement / bandwidth-extension models such as
  **resemble-enhance** or **AudioSR** turn 16 kHz voices into full-band 44.1/48 kHz. `install`
  writes them as `mods/data/Geb/<name>.geb` (16-bit PCM WAV); the game takes the sample rate from
  the file, so nothing else is needed. Turn on `[System] Mods=1` (default).
* **Music**: `extract` decodes the Bink audio with ffmpeg. Music restoration / super-resolution
  models (AudioSR's general model, for example) restore the top octave. To put a track back it has
  to be Bink again: RAD Video Tools (free, Windows) -> "Bink it!" -> audio only, highest quality,
  save as `mods/data/Dee/<same hash>.dee`.
* **Sound effects**: `extract --sfx <folder of .smp>` (from `tools/arc/extract.py`) decodes the
  Xbox ADPCM to WAV for restoration. Loading replacements back into the game is not done yet.

`--builtin` only resamples to 48 kHz (a clean file, no new detail), to test the round trip.

The models named here are third-party open-source projects with their own licences and
requirements; check each project's instructions for its exact command line.
