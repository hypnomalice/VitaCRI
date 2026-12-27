# VitaCRI

Clean-room, MIT-licensed **CRIWARE `.ADX` audio decoder, `.AFS` archive reader, and `.SFD` Sofdec video helper** written in C11 for the PlayStation Vita (`VitaSDK`).

Built for Sega, Sonic Team, and Atlus ports (GameCube, PS2, Dreamcast) — designed to pair cleanly with [VitaAudio](https://github.com/hypnomalice/VitaAudio) and [VitaMedia](https://github.com/hypnomalice/VitaMedia).

## Features

- **CRI `.ADX` Decoder (`vcri_adx_*`)**:
  - Clean-room v3 and v4 decoder (encoding types 3 & 4, mono and stereo, exact 2nd-order high-pass IIR predictor).
  - Sample-accurate seamless looping (`loop_start_sample` → `loop_end_sample`), arbitrary sample seeking, optional Type 8/9 XOR decryption key support, and ARM NEON stereo interleaving (`vst2_s16`) on Vita.
  - Streams directly from files, memory buffers, or zero-extraction entries inside an open `.AFS` archive.
- **CRI `.AFS` Container Reader (`vcri_afs_*`)**:
  - Parses both AFS v1 (`AFS\0`) and AFS v2 (`AFS `) archives including the optional 48-byte filename/timestamp directory table.
  - Case-insensitive filename lookup (`vcri_afs_find`) and random-access entry reads.
- **CRI `.SFD` Sofdec Helper (`vcri_sfd_*` + `tools/vcri_sfd_to_mp4.py`)**:
  - Inspects MPEG-PS pack headers, sequence header dimensions, and Sofdec tags.
  - Resolves pre-transcoded hardware-decodable `.mp4` sidecars for direct zero-CPU playback through `VitaMedia` (`SceAvPlayer`), paired with an offline batch `ffmpeg` transcoder (`tools/vcri_sfd_to_mp4.py`).
- **Optional Zero-Dependency `VitaAudio` Bridge (`<vitacri/vitacri_vaudio.h>`)**:
  - Header-only `vcri_adx_pump_vitaaudio()` feeds decoded ADX frames straight into a Core-2 `VitaAudio` stream ring.

## Building

```sh
cmake -S . -B build \
  -DCMAKE_TOOLCHAIN_FILE="$VITASDK/share/vita.toolchain.cmake" \
  -DCMAKE_BUILD_TYPE=Release
cmake --build build -j"$(nproc)"
cmake --install build --prefix "$VITASDK/arm-vita-eabi"
```

## Host Unit Tests

```sh
gcc -std=c11 -O2 -Wall -Wextra -Werror -DVITACRI_HOST_ONLY -Iinclude \
  tests/test_vitacri.c src/vcri_adx.c src/vcri_afs.c src/vcri_sfd.c \
  -lm -o /tmp/test_vitacri && /tmp/test_vitacri
```

## License

MIT — see [LICENSE](LICENSE).
