# Third-party code copied into Kosmos files

Whole vendored libraries are listed in `VERSIONS.md` with their licence files in their folders. This file lists code
**ported into Kosmos's own files** from other permissively licensed projects (docs/RESEARCH.md §28). Exported games
must ship this file.

| Kosmos file | From (project, path) | Licence | Copyright |
|---|---|---|---|
| `engine/voxel_dc.cpp` (QEF / Jacobi SVD solver) | BinaryMeshFitting, `BinaryMeshFitting/qef_simd.h` (itself Nick Gildea's public-domain qef_simd), rewritten as scalar C++ | MIT | Copyright (c) 2018 John ("Lin20") |
