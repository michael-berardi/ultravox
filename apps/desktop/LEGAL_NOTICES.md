# Legal notices

UltraVox builds on [OpenSuperWhisper](https://github.com/Starmel/OpenSuperWhisper) by Starmel and other open-source software listed below.

## Product and source licensing

Source code and documentation distributed in this repository are available under the [MIT License](../../LICENSE), subject to the third-party notices below.

UltraVox Pro binaries, hosted services, private release infrastructure, and commercial entitlements are provided separately by Pareto Cybernetics. The MIT license does not grant rights to the UltraVox or Pareto Cybernetics names, logos, signing identities, or product identity.

## Third-party software

UltraVox includes or depends on the following open-source projects:

- [OpenSuperWhisper](https://github.com/Starmel/OpenSuperWhisper): MIT License
- [Phonon-2](https://huggingface.co/FermionResearch/Phonon-2): model weights CC-BY-4.0, Copyright 2026 Fermion Research, derived from [NVIDIA Parakeet TDT 0.6B v3](https://huggingface.co/nvidia/parakeet-tdt-0.6b-v3) (CC-BY-4.0, Copyright NVIDIA Corporation); the five-value encoder weights were re-trained and quantised by Fermion Research. The native CPU engine libraries are Apache-2.0 (see `third_party/phonon2`)
- [FluidAudio](https://github.com/FluidInference/FluidAudio): used under its respective license
- [voice-glow](https://libraries.dev/voice), version 0.3.0: MIT License; Copyright (c) 2026, Jakub Antalik. The complete notice is bundled in `licenses/voice-glow.MIT.txt`.
- [libogg and libvorbis](https://xiph.org), [zstd](https://github.com/facebook/zstd): BSD 3-Clause License
- [nestegg](https://github.com/mozilla/nestegg), [libsodium](https://libsodium.org): ISC License
- On Windows and Linux also: [whisper.cpp](https://github.com/ggml-org/whisper.cpp): MIT License; [OpenSSL](https://www.openssl.org): Apache License 2.0; [Opus](https://opus-codec.org): BSD 3-Clause License; tables from [vo-aacenc](https://github.com/mstorsjo/vo-aacenc): Apache License 2.0; [Unicode](https://www.unicode.org) data: Unicode License v3; [dr_mp3](https://github.com/mackron/dr_libs) and [SQLite](https://sqlite.org): public domain
- [Clack](https://github.com/michael-berardi/clack) and [Bezel](https://github.com/michael-berardi/bezel): Apache License 2.0

The full texts are bundled in `licenses/`.

All third-party licenses and notices remain the property of their respective owners. Any trademarks are the property of their respective owners.

## Copyright

Original OpenSuperWhisper copyright: Copyright (c) 2024 OpenSuperWhisper.
UltraVox source modifications: Copyright (c) 2026 Pareto Cybernetics.
UltraVox and Pareto Cybernetics branding: All rights reserved.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY, FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT.
