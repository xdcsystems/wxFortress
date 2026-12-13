# Third-Party Notices

This file lists third-party material that is incorporated into the wxFortress source tree
itself (as opposed to vendored git submodules under `external/`, which carry their own
license files).

## BioCore (`external/BioCore/`)

**Origin:** MindCopy biophysical neuron simulator by **Vitaly A. Feshin**

- Project site: http://mindcopy.ru
- https://github.com/vitaf/BioNeuronCore
- https://github.com/vitaf/BioNeuronStudio

**What was adapted:** the multi-compartment biophysical core architecture, the `.bion` v14
binary wire format and its numeric identifiers (modifier, ion, neurotransmitter and gene IDs),
selected ion-channel / receptor / transporter equations and calibrated neuron blueprints.

**How it was adapted:** only the required biophysical code and data were selected; they were
re-implemented in C++17 on a structure-of-arrays engine with Hines Crank-Nicolson and
Scharfetter-Gummel solvers, all comments were translated to English, and audited
biophysical / numerical defects were fixed. No GUI, GPU kernel, daemon / IPC or plugin loader
code from the upstream projects is included.

**Permission:** incorporated with the explicit consent of the author.

**Upstream license:** proprietary Source-Available, ALL RIGHTS RESERVED. The upstream code is
free for non-commercial, research and educational use; **commercial use requires a separate
agreement with the author** (Vitaly A. Feshin, MindCopy).
