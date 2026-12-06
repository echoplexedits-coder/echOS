# PHASE5_GPU_CAPABILITIES — PROJECT AURORA VI Phase 5

## Device

- QEMU `-device virtio-gpu-pci` (plain 2D, no GL/virgl). Modern PCI transport.
- PCI 0x1AF4:0x1050. Driver: `kernel/drivers/virtio_gpu.c`.

## VirtIO-GPU command set implemented

| Command | Code | Implemented? | Notes |
|---|---|---|---|
| GET_DISPLAY_INFO | 0x0100 | No (not needed) | scanout size taken from gfxipc |
| RESOURCE_CREATE_2D | 0x0101 | Yes | B8G8R8X8_UNORM, full scanout size |
| RESOURCE_UNREF | 0x0102 | Yes | destroy path |
| SET_SCANOUT | 0x0103 | Yes | scanout 0 |
| RESOURCE_FLUSH | 0x0104 | Yes | damage region |
| TRANSFER_TO_HOST_2D | 0x0105 | Yes | damage bbox |
| RESOURCE_ATTACH_BACKING | 0x0106 | Yes | one mem entry = framebuffer phys |
| RESOURCE_DETACH_BACKING | 0x0107 | No | not needed (destroy unrefs) |

## 2D operation capability table

| Operation | Supported? | Implementation strategy |
|---|---|---|
| Rectangle fill | **No** | CPU software renderer; no VirtIO-GPU command for it |
| Image blit | **No** | CPU software renderer; no VirtIO-GPU blit command |
| Alpha blending | **No** | CPU software renderer; no blend command |
| Surface copy | **No** | CPU software renderer |
| Scaling | **No** | CPU software renderer |
| Rotation | **No** | CPU software renderer |
| Rectangle present (transfer+flush) | **Yes** | TRANSFER_TO_HOST_2D + RESOURCE_FLUSH on damage bbox |
| Full-frame present | **Yes** | same, full scanout |
| Resource create/destroy | **Yes** | RESOURCE_CREATE_2D / RESOURCE_UNREF |
| Backend disable/recovery | **Yes** | resource-level reset + software fallback |

## Conclusion

The selected device/protocol (plain virtio-gpu-pci) supports only **presentation**:
transfer of a CPU-composed region into the host scanout and flush. There is no
native 2D rendering command (no fill, blit, blend, scale, rotate). Real
GPU-side 2D rendering is therefore NOT available on this device. The CPU
remains the renderer; the GPU accelerates only the final transfer/present.

VirGL/3D contexts (VIRTIO_GPU_CMD_CTX_CREATE etc.) would require a GL-capable
host device (`virtio-gpu-gl`) and a virglrenderer, which is out of scope and
not provisioned by `scripts/run-qemu.sh`. Not investigated as a code change.
