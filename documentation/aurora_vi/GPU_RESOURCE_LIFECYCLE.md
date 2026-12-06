# GPU_RESOURCE_LIFECYCLE — PROJECT AURORA VI

## Current implementation

- One VirtIO-GPU resource (id 1) created on first present.
- Backing memory = Limine framebuffer guest physical address (size = screen size).
- Scanout 0 bound to the resource.
- Resource reused across all subsequent presents (transfer + flush only).
- No destroy path yet; resource lives for the lifetime of the graphics session.

## Safety properties

- Resource is not destroyed while operations are outstanding (operations are
  synchronous, so none are outstanding after each present returns).
- Bounds: transfer region clipped to scanout dimensions in gpu_present_region.
- Overflow: offset computed as (y*stride + x)*4 with uint64 arithmetic.

## Remaining work

- Explicit resource destroy + recreate on device reset.
- Repeated alloc/free stress test.
- CPU/GPU ownership tracking tokens.
- Device-reset recovery path.
