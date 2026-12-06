# PHASE5_GPU_FAILURE_RECOVERY — PROJECT AURORA VI Phase 5

- Command timeout → `available=false` → software fallback; desktop continues.
- Resource destroy/recreate validated in self-test (present after recreate OK).
- Resource-level reset (no transport reset) keeps present working.
- No transport-level reset attempted (broken on this QEMU).
- Backend disable at startup if unavailable; gfxserver prints backend mode.
- All failures logged; no silent swallowing.
