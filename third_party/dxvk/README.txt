DXVK 3.1.1 (https://github.com/doitsujin/dxvk, zlib licence: LICENSE), d3d9.dll only, 32-bit.
Shipped in the release as Game\dxvk\d3d9.dll; [Display] Renderer=1 loads it from there (graphics.cpp),
the system's d3d9.dll is never replaced. Built by tools/release/build_dxvk.sh.
