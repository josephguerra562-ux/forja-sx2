# Mesa pieces built for Forja SX2

`ps4-love-style.cmake` (`ps4_link_mesa`) links `libaco-gfx7-sin-flat.a` in place of the SDK's
`mesa/src/amd/compiler/libaco.a`, after checking its sha256. Since the 288 in the app.

- **What it is:** RADV's shader compiler (ACO) from Mesa 26.0.8 (MIT license, archive.mesa3d.org,
  sha256 `caf1c0061a68e88dfa74967a7e780c0e85d65b6c4e334cd69095a5dc54ad78bc`). It's built with the SDK's
  recipe: the same PS4 Mesa patch, clang 21, `-march=btver2`, and the same meson options. Built without
  `aco-gfx7-sin-flat.patch`, it gives the same code as the SDK's `libaco.a` in all 45 objects.
- **Why:** on GFX7 (the PS4's GPU), ACO compiles every access through a GPU pointer (buffer device
  address) to FLAT instructions. Those hung the PS4's GPU every time. `aco-gfx7-sin-flat.patch` makes
  GFX7 use MUBUF with 64-bit addresses (`addr64`) instead, as GFX6 does.
- **Tests:**
  - On the PC, RADV for Bonaire through Mesa's drm-shim: 24 `flat_*` instructions became 0.
  - On the PS4, compilation 287: no hang with every pointer program on.
- **Rebuilding it:** the lab's `herramientas/compilar_en_la_pc/compilar_aco.sh sin-flat` script, in WSL
  (Ubuntu 24.04).
