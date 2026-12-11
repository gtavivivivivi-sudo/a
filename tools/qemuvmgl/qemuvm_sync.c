/* pipe_resource -> virgl_hw_res; kept apart so the winsys itself needs no driver-internal headers */
#include "virgl/virgl_resource.h"
#include "virgl_qemuvm_winsys.h"

void
virgl_qemuvm_surface_sync(struct pipe_resource *pres, int from_host)
{
	if (pres != NULL) {
		virgl_qemuvm_hw_res_sync(virgl_resource(pres)->hw_res, from_host);
	}
}
