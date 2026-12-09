# Third party notices

CodeMan is MIT licensed (see [LICENSE](LICENSE)). It builds in the following. Packages carry this file and each
project's full license text, in `licenses/`.

## Built into CodeMan

| | License | |
|---|---|---|
| [Tm-UI-Kit-Cpp](https://github.com/Mr0btain/Tm-UI-Kit-Cpp) 0.1, and what it builds in (below) | MIT | Copyright (c) 2026 Mr0btain |
| [tree-sitter](https://github.com/tree-sitter/tree-sitter) 0.27 | MIT | Copyright (c) 2018 Max Brunsfeld |
| [tree-sitter-c](https://github.com/tree-sitter/tree-sitter-c) 0.24 and [tree-sitter-cpp](https://github.com/tree-sitter/tree-sitter-cpp) 0.23, and the highlight queries the packs adapt from them | MIT | Copyright (c) 2014 Max Brunsfeld |
| [tree-sitter-java](https://github.com/tree-sitter/tree-sitter-java) 0.23, and its highlight queries | MIT | Copyright (c) 2017 Ayman Nadeem |
| [tree-sitter-cmake](https://github.com/uyha/tree-sitter-cmake) 0.7 | MIT | Copyright (c) 2025 Uy Ha |
| [tree-sitter-kotlin](https://github.com/fwcd/tree-sitter-kotlin) 0.3 | MIT | Copyright (c) 2019 fwcd |
| [wasmtime](https://github.com/bytecodealliance/wasmtime) 48 (its C API) | Apache-2.0 WITH LLVM-exception | The Wasmtime Project Developers |
| [libvterm](https://www.leonerd.org.uk/code/libvterm/) 0.3 | MIT | Copyright (c) 2008 Paul Evans |
| [PCRE2](https://github.com/PCRE2Project/pcre2) 10.45 | BSD-3-Clause, with the PCRE2 exception | Copyright (c) 1997-2007 University of Cambridge; (c) 2007-2024 Philip Hazel; (c) 2009-2024 Zoltan Herczeg |
| [efsw](https://github.com/SpartanJ/efsw) 1.7 | MIT | Copyright (c) 2020 Martín Lucas Golini |
| [miniz](https://github.com/richgel999/miniz) 3.1 | MIT | Copyright 2013-2014 RAD Game Tools and Valve Software; Copyright 2010-2014 Rich Geldreich and Tenacious Software LLC |
| [nlohmann/json](https://github.com/nlohmann/json) 3.12 | MIT | Copyright (c) 2013-2025 Niels Lohmann |

## Built in through the kit

| | License | |
|---|---|---|
| [RmlUi](https://github.com/mikke89/RmlUi) 6.3, with its SDL3, OpenGL 3 and DirectX 12 backends | MIT | Copyright (c) 2008-2014 CodePoint Ltd, Shift Technology Ltd, and contributors; (c) 2019-2026 The RmlUi Team, and contributors |
| [SDL](https://github.com/libsdl-org/SDL) 3 | zlib | Copyright (C) 1997-2026 Sam Lantinga |
| [FreeType](https://freetype.org) 2 | The FreeType License (FTL), chosen of its two | Portions of this software are copyright © 2026 The FreeType Project (www.freetype.org). All rights reserved. |
| [lunasvg](https://github.com/sammycage/lunasvg), with [plutovg](https://github.com/sammycage/plutovg) | MIT | Copyright (c) 2020-2025 Samuel Ugochukwu |
| [stb](https://github.com/nothings/stb) image and image write | Public domain, or MIT | Sean Barrett |
| Barlow, Atkinson Hyperlegible and JetBrains Mono fonts | SIL Open Font License 1.1 | |
| [Feather](https://feathericons.com) icons, which CodeMan's own icons follow | MIT | Copyright (c) 2013-2023 Cole Bemis |

## What the full packages add

The full packages (`codeman-full-…`) also hold tools CodeMan runs as separate programs, each in its own folder
under `tools/` with its own license: clangd (Apache-2.0 WITH LLVM-exception), Eclipse JDT LS and java-debug (EPL-2.0),
kotlin-lsp (Apache-2.0), CodeLLDB (MIT, with LLDB under Apache-2.0 WITH LLVM-exception), Eclipse Temurin (GPL-2.0
WITH Classpath-exception-2.0), Gradle (Apache-2.0) and Apache Maven (Apache-2.0). The small packages download the
same tools when they're first needed.
