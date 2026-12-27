# Changelog

## 1.0.0 - 2026-12-27
- Initial clean-room MIT release of VitaCRI:
  - CRI `.ADX` v3/v4 mono/stereo decoder with exact IIR coefficients, seamless looping, seeking, XOR key support, and ARM NEON stereo interleaving.
  - CRI `.AFS` v1/v2 archive reader with filename directory lookup and direct ADX streaming.
  - CRI `.SFD` MPEG-PS inspector, `.mp4` sidecar resolver, and `tools/vcri_sfd_to_mp4.py` batch transcoder.
  - Optional header-only `VitaAudio` streaming bridge (`<vitacri/vitacri_vaudio.h>`).
  - Host `-Werror` unit test suite and GitHub Actions CI.
