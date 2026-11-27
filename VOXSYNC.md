# VoxSync

VoxSync is a free plugin that lines up a vocal double with its guide: in time, without changing its pitch.
It is a VST3 with ARA, so in DAWs that support ARA it reads the clips straight from the timeline.

## Where it comes from

VoxSync is a **modified version of Sillage**, the plugin of the [flibuste-align](https://github.com/LeTournedosRossini/flibuste-align)
project by **Jean Eudes L'Hoste (Le Tournedos Rossini)**. Changes by Harel Matzrafi, from November 2026:
the name VoxSync, ARA support (`adapter-juce/src/VoxSyncARA.*`, `VoxSyncAraPanel.*`), the voice and sustain
analysis (`core/src/Voice.cpp`, `core/src/Sustain.cpp`), and the installers (`installer/`).

## Licence

Like Sillage, VoxSync is free software under the **GNU Affero General Public License v3 or later**
(`adapter-juce/LICENSE-AGPL-3.0`); the alignment library under it is GPL v3 or later (`LICENSE`).
You can use it, share it and change it under those terms. This repository is its complete source code.

Third-party parts: JUCE 8 (AGPL v3), Neptune theme files (AGPL v3 only), Rubber Band (GPL v2 or later),
Signalsmith Stretch and Linear (MIT), dr_wav (public domain / MIT-0), ARA SDK (Apache 2.0).

## Building

- Windows: `cmake -S . -B build -DCMAKE_BUILD_TYPE=Release -DARA_SDK_PATH=<ARA_SDK folder>`, build the
  `Sillage_VST3` target, then make the installer with NSIS: see `installer/windows/VoxSync.nsi`.
- Mac: `.github/workflows/voxsync-mac.yml` builds a universal VST3 with ARA and the `.pkg` installer
  (Actions > Build VoxSync for Mac > Run workflow).
