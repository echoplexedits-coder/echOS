# GPU Test Report — EchOS

## Automated tests

- `scripts/test-gpu.sh` (new): BIOS boot in software-only and VirtIO-GPU modes,
  checks serial markers. Result: all 6 checks pass.
- `make test-gfx`: 33/33 (software mode).
- `make test-gfx-stress`: 42/42 (both modes).
- `make test-damage`: 27/27.
- `make test-latency`: 46/46.

## GPU discovery

- No device: `GPU : no VirtIO-GPU device found` + `GPU : software fallback active`
  + `GPU selftest: no GPU, software fallback active`. No panic.
- With `-device virtio-gpu-pci`: `GPU : VirtIO-GPU detected and initialized
  (modern transport)` + `GPU : accelerated backend active` +
  `GPU selftest: present OK (1280x800)`. No panic.

## Fallback

- GPU init failure path sets `VIRTIO_STATUS_FAILED` and returns false; kernel
  continues on software framebuffer. Validated by absence of device.

## VirtIO negotiation

- Feature negotiation requests no optional features; `FEATURES_OK` checked.
- Queue 0 (control) initialized; polled completion used.

## Resource lifecycle

- Single resource (id 1) created once; backing attached to framebuffer physical;
  scanout 0 bound. Re-present reuses the resource (transfer+flush only).

## Device failure / invalid access

- Not yet covered by automated tests beyond init-failure fallback. Listed as
  remaining work.

## BIOS and UEFI

- BIOS boot verified in both modes. UEFI not re-tested with GPU device here
  (TCG ~430 s); software UEFI path unchanged by this change set.
