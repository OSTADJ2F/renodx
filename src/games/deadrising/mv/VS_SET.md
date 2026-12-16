# Motion vector material VS rule

The material VS set is not a hash list: it differs per scene (the main pass in the mall uses VS such as 0x0A79D107, 0x58838EFA, 0x18627C9A, 0x0ACA07C7, 0x87B50D14, 0x45CDDD64, none of which were in the first list). It is detected at runtime in `mv_capture.hpp` (`OnInitPipeline`).

## Rule

When a vertex shader pipeline is created, its DXBC reflection (RDEF chunk) is parsed by a small bounds-checked parser local to `mv_capture.hpp`. The VS is a material VS when the cbuffer bound at b0 has:

| Variable | Byte offset | Register |
|---|---|---|
| `gXfViewProj` | 0 | c0 |
| `gXfJointWorld` (64 matrices) | 816 | c51 |
| `gXfMatrixMapFactor` | 4336 | c271 |

Evidence for the layout: DevKit disassembly of 0x3C72D815 and PS 0x0AA91FC2, plus the local decompile `deadrising\re\velocity\live\restore\0xF68916EC.vs_5_0.hlsl`. Parsing needs no game shader dumps.

`gXfViewProj` is recorded with its `D3D_SVF_USED` flag (`uses_viewproj`). Only material VS that read it vote for the frame camera.

- The render thread caches the verdict per pipeline handle, so draw-time lookup takes no lock.
- `IsMaterialVs(hash)` is true for every hash seen drawing so far, because the hash is resolved on the first draw of each material pipeline. It scans at most 64 atomic hashes without locking.

## Camera

Material draws with a pixel shader whose VS uses `gXfViewProj` vote with the c0..c3 they carry, read at unmap. At most 4 distinct matrices are tracked per frame. The leader so far is `CurViewProj()` (provisional until the frame has enough draws). `PrevViewProj()` is the previous frame's winner. Fixed-matrix overlay draws (for example 0x3C72D815 draws 100/220 with a constant matrix) lose the vote to the main camera.

## Observed hashes

Hashes seen on material VS in earlier captures. The list is not authoritative; the final per-VS table in `runtime\mvcap.txt` (draws, with_ps, uses_viewproj) is.

- Main-pass snapshot (MV-FEASIBILITY, MSAA 8x scene): 0x3F055C1A, 0xE8F17E80, 0x384B3481, 0x9C20017F, 0x011F127C, 0xF68916EC, 0xD7D4A961, 0xB2A88707, 0x3E168B22, 0x4342D4BA, 0x3D0748FA, 0x3C72D815.
- Constant-palette VS in mvthrow, no PS (depth-only): 0x18F42485, 0x352689E4. With PS: 0x0C423EBD, 0x7E2FAC94, 0xF69EEF57.
- Mall scene, mvcap run 2: 0x0A79D107, 0x58838EFA, 0x18627C9A, 0x0ACA07C7, 0x87B50D14, 0x45CDDD64.

## Notes

- Draws with no PS (depth-only) never supply the camera or the matrix map.
- A skinned VS can hold non-zero junk at c51..c53 (seen on 0x384B3481). Constant-palette status requires a node-table match, never just non-zero constants.
- No velocity-pass VS (0xCEEBA88A, 0x21855907, 0x7A442173) was checked; they run only with the game's Motion Blur on.

## Pixel shaders

- Every wrapped main-pass PS (XfMaterialStandard, XfMaterialShadowReceiver) reads TEXCOORD14/15 and writes `SV_Target1 = float4(MvFromClip(cur, prev), 0, 0)` (`mv/mv_output.hlsli`).
- The XfMaterialStandard VS write SV_ClipDistance before TEXCOORD14/15, so the PS declares an unused `SV_ClipDistance0` input to put TEXCOORD14/15 on the same registers. `tools\verify_mv_ps.py` checks the link for every PS/VS pair.
- XfMaterialStandard with MULTITEXTURE_GLASS: no MV (transparent). It is not wrapped and has no `SV_Target1`.
