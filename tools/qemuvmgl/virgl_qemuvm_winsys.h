#ifndef VIRGL_QEMUVM_WINSYS_H
#define VIRGL_QEMUVM_WINSYS_H

struct virgl_winsys;
struct virgl_hw_res;
struct pipe_resource;

/* Opens QemuVMVirtGPU, creates the 3D context; NULL when the device or the kernel driver is not there. */
struct virgl_winsys *virgl_qemuvm_winsys_create(void);

/*
 * The host texture was made from an IOSurface (resource_from_handle): copy the surface's pages to the
 * host (from_host = 0, after the CPU wrote it) or back from the host (from_host = 1, after the GPU
 * rendered into it). Does nothing for any other resource.
 */
void virgl_qemuvm_surface_sync(struct pipe_resource *pres, int from_host);
void virgl_qemuvm_hw_res_sync(struct virgl_hw_res *res, int from_host);

/* Log line teed into the kernel log (write to /dev/null, patch 0044). */
void sweet_drm_log(const char *fmt, ...);

#endif
