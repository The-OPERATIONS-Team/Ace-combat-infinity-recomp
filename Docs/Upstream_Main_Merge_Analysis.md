# Upstream v0.9.2 merge outcome

Commit `d1b7466` merged upstream `ed4c978` into `ACI-CN-Dev` at `988f196`. The version of this file at that commit contains the full pre-merge analysis.

The subsequent merge `12345b7` restored the P2P tests and added draw binding reuse and full descriptor matching. See the [main-fix integration record](Main_Fix_Integration.zh-CN.md) in Chinese.

## Decisions at the first merge

- Adopted upstream F4 settings, optional VR, frame pacing patches and renderer architecture. Kept upstream's default-on half-texel correction, tree point sizing and heat distortion fix. `RSX_TXLHALF` and `RSX_PSIZEMAX` read from `[RenderingFixes]` first, falling back to `[Advanced]` for missing entries.
- Used upstream layered copies and writeback in `vk_dres.inc` and `vk_xfer.inc`. The old transfer code referenced the removed `Surf.write_id` and `g_surface_write_id`. Left out the dependent DRES cache and the older draw state and descriptor caches.
- Retained Dev SPU scheduling options, event logging controls, MLAA retry diagnostics, hash-guarded MLAA specialization, and performance and rendering notes. Accepted the upstream P2P listening descriptor fix and removal of the old P2P tests.
- For separate output directories, `tools/generate.py` synchronizes project build files, runtime sources and headers including settings, VR, PPU, SPU and networking. The default `gen/` output skips this step to avoid copying files onto themselves.

Regenerated game sources and built Release `game.exe` and `rsxreplay.exe`. Verified the tracked runtime files in the build tree and the Release example configuration against the repository. SPU dispatch and all three MLAA loop equivalence checks passed. Main menu, F4, flight visuals, multiplayer, VR and frame times remain unverified on the merged build. Historical benchmarks are for reference only.
