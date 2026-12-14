# Third-Party Notices

This file lists third-party material that is incorporated into the wxFortress source tree
itself (as opposed to vendored git submodules under `external/`, which carry their own
license files).

## BioCore (`external/BioCore/`)

**Origin:** MindCopy biophysical neuron simulator by **Vitaly A. Feshin**

- Project site: http://mindcopy.ru
- https://github.com/vitaf/BioNeuronCore
- https://github.com/vitaf/BioNeuronStudio

**What was adapted:** the multi-compartment biophysical core architecture, the `.bion` v14 / v15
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

**License of the adapted library and of derived builds:** the adapted library itself
(everything under `external/BioCore/`, built as the `wxfortress_biocore` static library) is a
derivative of the upstream code and inherits its terms: it is licensed for **non-commercial,
research and educational use only**. The same restriction applies to every binary or build
that links `wxfortress_biocore`: `wxFortress` and the `ut_Fortress` test executable when BioCore
is enabled, and the `ut_BioCore` and `ut_BioCoreCurator` test executables. Commercial use of
`external/BioCore/`, or of any build linking it, requires a **separate agreement with
Vitaly A. Feshin**. The license of the remaining wxFortress sources does not apply to
`external/BioCore/` and does not relax these terms.

**Tests:** the port is covered by two headless GoogleTest suites:

- `ut_BioCore` (`tests/ut_BioCore.cpp`, `tests/ut_BioCoreStage2.cpp`): 78 active tests -- 76
  functional/biophysical tests run by the `run_tests` target plus 2 `Perf.*` timing benchmarks
  run by the separate `run_perf` target -- and 2 opt-in 60-minute soak tests.
- `ut_BioCoreCurator` (`tests/ut_BioCoreCurator.cpp`): 14 headless integration tests run by the
  `run_tests` target.
