# Measurements for "Add AVX2 trellis quantization"

`run.sh` makes every number in the pull request. What it printed is in `raw/`.

| File | What it does |
| --- | --- |
| `part.c`, `part.py` | time `quantize_trellis()` alone inside a normal compression, old and new library in turn |
| `resize.c`, `ab.py` | time a whole resize (load, shrink, save) with libvips linked with the old and the new library |
| `difft.c` | gives random blocks, tables and settings to the old and the new function and compares all they return |
| `grid.sh` | compares the files, messages and exit codes of `cjpeg` over 5,346 sets of options |
| `enc.c` | hashes files written with random settings of the library's API |
| `builds.sh`, `crops.py` | compares the files that 41 builds (compilers and flags) of the old and new `cjpeg` write |
| `images.sh` | downloads the test images: the Kodak suite (released for unrestricted use) and a NASA photo (public domain) |

Each timing alternates old and new, starts a fresh process for each run, stays on one CPU, and checks the hash of the output every time.

The whole resize was measured four times, because other programs on the machine disturbed single rounds. `raw/resize-run1.tsv` to `raw/resize-run4.tsv` are the four runs. The pull request has the medians of all 32 rounds and the range of the four runs.
