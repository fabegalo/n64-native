# Third-party notices

The Windows package includes the [NativeAchievements adapter](https://github.com/fabegalo/native-achievements/tree/42862c413ccb1176c8495c46a29fd45ae7f65c5a) (BSD-3-Clause) and [rcheevos](https://github.com/RetroAchievements/rcheevos/tree/v12.5.0) (MIT). See LICENSE-native-achievements.txt and LICENSE-rcheevos.txt in that package. Linux and macOS CLI packages omit both libraries. Source builds can enable the SDK for the Qt launcher and interactive sessions. No game, firmware or prepared game code is included.

## Desktop launcher

The desktop launcher uses [Qt 6.12.1](https://www.qt.io/) (Core, Network, Gui, Qml, Quick, Quick Controls, Svg and the image-format plugins) under the LGPL-3.0, linked dynamically. The Windows package carries the unmodified official Qt libraries next to `n64-launcher.exe`, where they can be replaced. Its `licenses/Qt` folder holds Qt's license texts, the third-party attributions inside Qt and links to the SHA-256-pinned source archives that correspond to the shipped binaries; [the lock](deps.lock.json) pins the same archives and the binary kits used to build. The package also carries the Microsoft Visual C++ runtime DLLs under the Visual Studio redistribution terms in `licenses/Microsoft/Redist.txt`. The launcher's own code and artwork are part of this project under BSD-3-Clause.

Policy, version rules and packaging conventions are adapted from [x360-native](https://github.com/fabegalo/x360-native/tree/701a6fcecfdbb1c80028252f8dfd8b4caba7fc07) under BSD-3-Clause. The upstream notice follows.

```text
Copyright (c) 2026, x360-native
All rights reserved.

Redistribution and use in source and binary forms, with or without
modification, are permitted provided that the following conditions are met:

1. Redistributions of source code must retain the above copyright notice, this
   list of conditions and the following disclaimer.
2. Redistributions in binary form must reproduce the above copyright notice,
   this list of conditions and the following disclaimer in the documentation
   and/or other materials provided with the distribution.
3. Neither the name of the copyright holder nor the names of its contributors
   may be used to endorse or promote products derived from this software
   without specific prior written permission.

THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS "AS IS"
AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT LIMITED TO, THE
IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR A PARTICULAR PURPOSE ARE
DISCLAIMED. IN NO EVENT SHALL THE COPYRIGHT HOLDER OR CONTRIBUTORS BE LIABLE
FOR ANY DIRECT, INDIRECT, INCIDENTAL, SPECIAL, EXEMPLARY, OR CONSEQUENTIAL
DAMAGES (INCLUDING, BUT NOT LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS OR
SERVICES; LOSS OF USE, DATA, OR PROFITS; OR BUSINESS INTERRUPTION) HOWEVER
CAUSED AND ON ANY THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY,
OR TORT (INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE
OF THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.
```

GitHub's checkout, upload-artifact and download-artifact actions run only in CI under MIT terms. See [the lock](deps.lock.json) for exact revisions. They are not part of the application or archives. See [the architecture review](docs/architecture.md) for integration limits.

## Windows compiler

Windows builds use the official [LLVM 23.1.7](https://github.com/llvm/llvm-project/releases/tag/llvmorg-23.1.7) tools under Apache-2.0 with LLVM exceptions. [The lock](deps.lock.json) pins their archives. `scripts/bootstrap_llvm.py` downloads them to the local folder, and no package includes them.

## Offline AOT developer tools

The source-only experiment builds [N64Recomp](https://github.com/N64Recomp/N64Recomp) by Wiseguy. The generated native probe uses its MIT header. Keep the following upstream license with any permitted redistribution. The CLI package excludes these tools and all generated probes. Never redistribute translations of commercial code.

```text
The MIT License (MIT)

Copyright (c) 2024 Wiseguy

Permission is hereby granted, free of charge, to any person obtaining a copy
of this software and associated documentation files (the "Software"), to deal
in the Software without restriction, including without limitation the rights
to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
copies of the Software, and to permit persons to whom the Software is
furnished to do so, subject to the following conditions:

The above copyright notice and this permission notice shall be included in
all copies or substantial portions of the Software.

THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN
THE SOFTWARE.
```

The [lock](deps.lock.json) pins the archives and exact license texts for ELFIO (Serge Lamikhov-Center, MIT), Rabbitizer (Decompollaborate, MIT), toml++ (Mark Gillard, MIT), fmt (Victor Zverovich and contributors, MIT with optional exception) and SLJIT (Zoltan Herczeg, BSD-2-Clause). The last is required to configure upstream CMake. The offline target does not build or link LiveRecomp or SLJIT. Their original notices remain in the local source trees. No N64ModernRuntime code is included.

## Optional Original GPU

The local diagnostic links [paraLLEl-RDP](https://github.com/Themaister/parallel-rdp) (© 2020 Themaister), [Granite](https://github.com/Themaister/Granite) (© 2017–2023 Hans-Kristian Arntzen) and [volk](https://github.com/zeux/volk) (© 2018–2023 Arseny Kapoulkine) under MIT. It uses [Vulkan-Headers](https://github.com/KhronosGroup/Vulkan-Headers) and [SPIRV-Cross](https://github.com/KhronosGroup/SPIRV-Cross) from Khronos and contributors under Apache-2.0 with individual file notices. The [bootstrap](scripts/bootstrap_gpu.py) preserves upstream notices and license files in each local source directory. The local patches in patches/ expose the RDRAM ranges accessed by paraLLEl-RDP and the Vulkan memory type allocated by Granite. The Vulkan SDK supplies the build-time shader compiler. The catalog package includes none of the renderer, compiled shaders or diagnostic binaries.

## Optional interactive session

The SDL adapter links [SDL 3.4.22](https://github.com/libsdl-org/SDL/tree/4efb4a0d95e8187a77f2574d197e6843e483c5bf) under the Zlib license. The source archive, revision and license hashes are fixed in the dependency lock. The local bootstrap preserves its upstream notices.

Copyright (C) 1997-2026 Sam Lantinga <slouken@libsdl.org>

This software is provided 'as-is', without any express or implied
warranty.  In no event will the authors be held liable for any damages
arising from the use of this software.

Permission is granted to anyone to use this software for any purpose,
including commercial applications, and to alter it and redistribute it
freely, subject to the following restrictions:

1. The origin of this software must not be misrepresented; you must not
   claim that you wrote the original software. If you use this software
   in a product, an acknowledgment in the product documentation would be
   appreciated but is not required.
2. Altered source versions must be plainly marked as such, and must not be
   misrepresented as being the original software.
3. This notice may not be removed or altered from any source distribution.

### Windows client preparation

The embedded CPython distribution includes the Python Software Foundation license in tools/python/LICENSE.txt. The launcher downloads [MinGit](https://github.com/git-for-windows/git) only if Git is missing. MinGit retains its upstream license files. Both versions and download hashes are in deps.lock.json.

scripts/rdp/slangmosh.hpp.zlib contains the compressed shader header generated from the locked paraLLEl-RDP sources (MIT, Copyright 2020 Themaister, see scripts/rdp/LICENSE). Reproduce it with scripts/bootstrap_gpu.py on a development build using the pinned glslc, then compress .local/aot/gpu/shaders/slangmosh.hpp with Python zlib at level 9. The package build and the runtime check the uncompressed SHA-256 against the lock.

## Cartridge cover index

The launcher embeds a separate [CC BY-SA 4.0](https://creativecommons.org/licenses/by-sa/4.0/)
index derived from [No-Intro and libretro-database contributors](https://github.com/libretro/libretro-database/blob/ebd053693daaf0b355afad39ef9a0d4d0c892f2f/metadat/no-intro/Nintendo%20-%20Nintendo%2064.dat).
It pairs cartridge checksums with matching regional filenames in
[Libretro Thumbnails](https://github.com/libretro-thumbnails/Nintendo_-_Nintendo_64).
Cover images are optional downloads and remain the property of their respective owners.
