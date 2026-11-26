# Third-party notices

Project-authored code and documentation are GPL-3.0-or-later; see [LICENSE](LICENSE).
Existing upstream notices and licenses remain applicable to their respective
portions. This grant does not cover the original Painkiller binaries, assets,
or generated code derived from those binaries.

## Included source dependencies

| Component | License | Local notice / source |
| --- | --- | --- |
| pcrecomp tools and derived lifting/runtime code | MIT | [LICENSE](reference/pcrecomp/LICENSE), [sources](reference/pcrecomp) |
| MojoShader, with local extensions for legacy shader semantics | Zlib | [LICENSE.txt](reference/mojoshader/LICENSE.txt), [sources](reference/mojoshader) |
| AMD FidelityFX FSR1 | MIT | [license.txt](reference/fsr1/license.txt), [sources](reference/fsr1) |
| minimp3 | CC0-1.0 | [LICENSE](reference/minimp3/LICENSE), revision in [dependencies.json](config/dependencies.json) |
| dlmalloc 2.8.6, relicensed in 2023 | MIT-0 | Standalone 2.8.6 source in the [Git mirror](reference/dlmalloc/doc/dlalloc-2.8.6/malloc.c), updated notice in [patch](patches/dependencies/dlmalloc.patch), [packaged text](licenses/dlmalloc.txt) |
| Arm ASTC Encoder | Apache-2.0 | [LICENSE.txt](reference/astcenc/LICENSE.txt), copyright notices retained in source |
| etcpak | BSD-3-Clause | [LICENSE.txt](reference/etcpak/LICENSE.txt) |
| bcdec, included with etcpak | MIT OR Unlicense; MIT used here | Both texts are in [bcdec.h](reference/etcpak/bcdec.h) |
| Shared Android launcher snapshot and project adaptations | Project GPL-3.0-or-later grant, except existing upstream notices | [android/launcher](android/launcher) |

The seven external source dependencies are pinned Git submodules; see
[.gitmodules](.gitmodules) and [config/dependencies.json](config/dependencies.json).
`tools/dependencies.py` prepares the required source subset in `build/dependencies/`
without modifying those upstream checkouts. The pcrecomp MIT notice also applies
to its derived portions in `tools/` and `android/runtime/`. The prepared MojoShader
includes changes inherited from the Heroes V port and must not be represented as
an unmodified upstream release. Local pcrecomp and MojoShader changes, and the
dlmalloc notice update matching the previously used standalone source, are stored
in [patches/dependencies](patches/dependencies).

## Build and packaged runtime dependencies

| Component | License / notice | Source or provenance |
| --- | --- | --- |
| glslang 11.11 from Android NDK 27.2 shaderc sources | Mixed BSD/MIT/Apache and other notices in [glslang.txt](licenses/glslang.txt) | [Khronos glslang](https://github.com/KhronosGroup/glslang/tree/11.11.0); built into the renderer for mod shaders |
| innoextract | Zlib; [text](licenses/innoextract.txt) | [dscharrer/innoextract](https://github.com/dscharrer/innoextract); reader receipt pins sources and binary |
| Boost | BSL-1.0; [text](licenses/boost.txt) | Reader dependency |
| bzip2 | bzip2 license; [text](licenses/bzip2.txt) | Reader dependency |
| liblzma | Public-domain notices and component-specific terms; [text](licenses/liblzma.txt) | Reader dependency |
| adrenotools and hooks, revision `8fae8ce` | BSD-2-Clause | [libadrenotools](https://github.com/bylaws/libadrenotools); pins in `config/vulkan-runtime.json` |
| linkernsbypass, used by adrenotools | BSD-2-Clause | [liblinkernsbypass](https://github.com/bylaws/liblinkernsbypass) |
| Mesa Turnip 26.0.0 R8 | Mesa MIT notice; community build has no complete license manifest | [Community build](https://github.com/K11MCH1/AdrenoToolsDrivers/releases/tag/v26.0.0-rc08); packaged as `libpk_turnip.so` |
| Mesa PanVK shared reference | Component-specific terms in `PanVK-JimVulkan-NOTICE.txt` | Shared reference `MANIFEST.json` and project SHA-256 pins |
| LLVM libc++ from NDK 27.2 | Apache-2.0 WITH LLVM-exception and included notices | Pinned runtime's `libcxx-ndk.txt` |

The Vulkan libraries and notices are external local inputs, validated against
[config/vulkan-runtime.json](config/vulkan-runtime.json). Their notice files are
copied into the APK's `assets/licenses/`. The community Turnip manifest limitation
remains relevant when deciding whether to redistribute that binary publicly.
The GOG reader and its companion receipt are supplied separately; the receipt
records source revisions, ABI, minimum API, page size, binary size and SHA-256.

Python build-time dependencies are Capstone (BSD) and pefile (MIT), installed
separately through `requirements.txt`. Android system libraries are supplied by
the operating system; SDK/NDK and Microsoft build tools are installed separately.

## Game-derived content and community fixes

The commercial game modules (including Bink, Miles and Havok code) and shaders
are supplied by the user. Lifting or translating these inputs does not change
their ownership or make them GPL-licensed.

The APK also packages selected files from **Randomguy7's Painkiller Fix Compilation
v4.4**, according to `config/fix-compilation.json`. Its archive is an external
input. Attribution and the exact included scope are recorded in
[fix-compilation-credits.txt](android/credits/fix-compilation-credits.txt) and
packaged in the launcher. Credit is not a license grant for these files.

All original copyright notices are retained. The project GPL grant applies only
to work for which the project contributors can grant those rights.
