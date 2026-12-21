# Notes

## 2026-12-21: the game reads its ROM from the zip

Players asked for installs that don't keep an unpacked copy of the ROM. Setup now keeps a copy of the player's
`fgtlayer.zip` in the install's `rom` folder, with `rom/zips.txt` naming the zip entry of each of the twelve
chips (found by CRC, so any MAME naming works). At start-up `port/pc/main.c` builds `prg.bin`, `banked.bin`,
`main.bin`, `sound.bin` and `wave.bin` in memory from the chips, byte for byte what `tools/extract_rom.py`
writes; `port/pc/romfs.c` is the zip reader and Deflate decoder (no outside library).

- Unpacked images still win when present (`baserom/` in the developer layout, or an older install).
- Setup installs the unpacked images first, then copies the zip in, moves the images aside and test-runs the game
  headless and muted from the zip. On success the images are deleted; on failure they go back and the zip copy
  and list are removed. A zip with entries the game can't read (not stored or Deflate, or encrypted) is
  installed unpacked as before.
- The online-play ROM hash is computed over the same five images in the same order, so zip and unpacked installs
  can still play each other.
- Uninstall also removes `rom/fgtlayer.zip` and `rom/zips.txt`.

Measured: frames 600, 1500 and 3000 identical from the zip and unpacked; start-up 0.32 s from the zip, 0.13 s
unpacked; a fresh install is 46 MB instead of 74 MB (the `rom` folder 26 MB instead of 54 MB).
