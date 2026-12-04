# Additional third-party notices

This file records the self-contained Philox adaptation introduced for SMS trials;
it is not a full inventory of Harmonia's existing linked or fetched dependencies.

## NVIDIA Real-Time Denoisers (NRD) — LicenseRef-NVIDIA-RTX-SDK

NRD is fetched as a separate third-party dependency, not incorporated under Harmonia's MIT
license. The native host integration pins NRD v4.18.0 commit
[`8f12a22fc90e6a3c7f5da4c9c3103633c842963a`](https://github.com/NVIDIA-RTX/NRD/tree/8f12a22fc90e6a3c7f5da4c9c3103633c842963a).
The complete custom NVIDIA RTX SDK license and supplement are in
[`licenses/NVIDIA-RTX-SDK.txt`](licenses/NVIDIA-RTX-SDK.txt). That license, rather than MIT,
governs NRD. This software contains source code provided by NVIDIA Corporation.

The validated native build uses no NRI or vendor Vulkan extension. Its direct dependency notices
are also retained:

- ShaderMake commit `3f01623a76b092ac127d2debd79a672f55d77665`: MIT,
  [`licenses/ShaderMake-MIT.txt`](licenses/ShaderMake-MIT.txt).
- MathLib commit `f8a21ea27028f34864f725f65b260a9384d75acb`: MIT,
  [`licenses/MathLib-MIT.txt`](licenses/MathLib-MIT.txt).
- ShaderMake's argparse component: MIT, copyright Yecheng Fu,
  [`licenses/ShaderMake-argparse-MIT.txt`](licenses/ShaderMake-argparse-MIT.txt).

DXC is used from the selected Vulkan SDK at build time and is not vendored by Harmonia. Packages
that separately redistribute a compiler or additional NRD sample code must carry those components'
own applicable notices and terms.

## Random123 / Philox — BSD-3-Clause

Algorithm/constants in `shaders/sms.slang` and known-answer data in
`tests/component/test_sms.cpp` reference Random123 commit
[`9545ff6413f258be2f04c1d319d99aaef7521150`](https://github.com/DEShawResearch/random123/tree/9545ff6413f258be2f04c1d319d99aaef7521150).
No Random123 library or headers are linked or fetched.

Copyright 2010-2012, D. E. Shaw Research.
All rights reserved.

Redistribution and use in source and binary forms, with or without
modification, are permitted provided that the following conditions are
met:

* Redistributions of source code must retain the above copyright
  notice, this list of conditions, and the following disclaimer.

* Redistributions in binary form must reproduce the above copyright
  notice, this list of conditions, and the following disclaimer in the
  documentation and/or other materials provided with the distribution.

* Neither the name of D. E. Shaw Research nor the names of its
  contributors may be used to endorse or promote products derived from
  this software without specific prior written permission.

THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS
"AS IS" AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT
LIMITED TO, THE IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR
A PARTICULAR PURPOSE ARE DISCLAIMED. IN NO EVENT SHALL THE COPYRIGHT
OWNER OR CONTRIBUTORS BE LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL,
SPECIAL, EXEMPLARY, OR CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT
LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS OR SERVICES; LOSS OF USE,
DATA, OR PROFITS; OR BUSINESS INTERRUPTION) HOWEVER CAUSED AND ON ANY
THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY, OR TORT
(INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE
OF THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.
