/*
 * Mesa virgl winsys over the QemuVMGLUserClient of the QEMUVM kernel
 * (patches 0075-0077 and 0084). It plays the role vtest or virtgpu-drm play on
 * other systems: Mesa's virgl gallium driver builds Gallium/GL commands, this
 * file hands them to the kernel, the kernel sends them to virglrenderer on the
 * host through virtio-gpu-gl-pci.
 *
 * Every call into the kernel is synchronous (the kernel waits for the host's
 * fence), so fences are trivially signaled and nothing is ever "busy".
 *
 * Status: written against Mesa 26.2.8 headers, never compiled with the iOS
 * toolchain and never run (U).
 */
#include <IOKit/IOKitLib.h>
#include <IOSurface/IOSurfaceRef.h>
#include <CoreFoundation/CoreFoundation.h>
#include <mach/mach.h>
#include <pthread.h>
#include <stdio.h>
#include <string.h>

#include "pipe/p_defines.h"
#include "pipe/p_state.h"
#include "frontend/winsys_handle.h"
#include "util/u_inlines.h"
#include "util/u_memory.h"
#include "virgl/virgl_winsys.h"
#include "virgl_qemuvm_winsys.h"

/* QemuVMGLUserClient external methods (iokit/Kernel/arm/QemuVMFramebuffer.cpp) */
enum {
	SEL_INFO = 0, SEL_CTX_CREATE = 1, SEL_CTX_DESTROY = 2, SEL_RES_CREATE = 3, SEL_RES_DESTROY = 4,
	SEL_CTX_ATTACH = 5, SEL_SUBMIT = 6, SEL_TRANSFER = 7, SEL_PRESENT = 8, SEL_CAPSET = 9,
	SEL_RES_FROM_SURFACE = 10,
};

#define QVWS_SUBMIT_MAX (272u * 1024)

struct virgl_hw_res {
	struct pipe_reference reference;
	uint32_t res_id;
	uint32_t slot;
	void *map;              /* the process's mapping of the backing */
	size_t map_size;
	bool attached;          /* attached to the context */
	uint32_t size;          /* storage size Mesa asked for (0 for an imported surface) */
	/* ResFromSurface: the backing is the IOSurface */
	IOSurfaceRef surface;
	uint32_t surf_stride;
	uint32_t surf_offset;
	uint32_t surf_w;
	uint32_t surf_h;
};

struct qvws {
	struct virgl_winsys base;
	io_connect_t conn;
	uint32_t ctx;
	pthread_mutex_t lock;
};

struct qvws_cmd_buf {
	struct virgl_cmd_buf base;
	struct qvws *ws;
	struct virgl_hw_res **res;
	unsigned nres;
	unsigned max_res;
};

static struct qvws *g_ws;

static inline struct qvws *
qvws(struct virgl_winsys *vws)
{
	return (struct qvws *)vws;
}

static inline struct qvws_cmd_buf *
qvws_cb(struct virgl_cmd_buf *cb)
{
	return (struct qvws_cmd_buf *)cb;
}

/* one lock for all calls: the user client is a single command queue anyway */
static kern_return_t
call(struct qvws *w, uint32_t sel, const uint64_t *in, uint32_t nin, const void *sin, size_t sinsz,
    uint64_t *out, uint32_t nout, void *sout, size_t soutsz)
{
	uint32_t nout_io = nout;
	size_t sout_io = soutsz;
	pthread_mutex_lock(&w->lock);
	kern_return_t kr = IOConnectCallMethod(w->conn, sel, in, nin, sin, sinsz, out, nout ? &nout_io : NULL,
	    sout, soutsz ? &sout_io : NULL);
	pthread_mutex_unlock(&w->lock);
	return kr;
}

/* teed to the kernel log through /dev/null (patch 0044) */
void
sweet_drm_log(const char *fmt, ...)
{
	char buf[512];
	va_list ap;
	va_start(ap, fmt);
	int n = vsnprintf(buf, sizeof(buf), fmt, ap);
	va_end(ap);
	if (n <= 0) {
		return;
	}
	FILE *f = fopen("/dev/console", "w");
	if (f != NULL) {
		fwrite(buf, 1, (size_t)(n < (int)sizeof(buf) ? n : (int)sizeof(buf) - 1), f);
		fputc('\n', f);
		fclose(f);
	}
}

static void
qvws_destroy(struct virgl_winsys *vws)
{
	struct qvws *w = qvws(vws);
	call(w, SEL_CTX_DESTROY, (uint64_t[]){ w->ctx }, 1, NULL, 0, NULL, 0, NULL, 0);
	IOServiceClose(w->conn);
	pthread_mutex_destroy(&w->lock);
	g_ws = NULL;
	FREE(w);
}

static int
qvws_get_fd(struct virgl_winsys *vws)
{
	(void)vws;
	return -1;
}

static void
res_destroy(struct qvws *w, struct virgl_hw_res *res)
{
	if (res->map != NULL && res->surface == NULL) {
		IOConnectUnmapMemory64(w->conn, res->slot, mach_task_self(), (mach_vm_address_t)(uintptr_t)res->map);
	}
	if (res->surface != NULL) {
		CFRelease(res->surface);
	}
	call(w, SEL_RES_DESTROY, (uint64_t[]){ res->res_id }, 1, NULL, 0, NULL, 0, NULL, 0);
	FREE(res);
}

static void
qvws_res_ref(struct virgl_winsys *vws, struct virgl_hw_res **dres, struct virgl_hw_res *sres)
{
	struct virgl_hw_res *old = *dres;
	if (pipe_reference(old ? &old->reference : NULL, sres ? &sres->reference : NULL)) {
		res_destroy(qvws(vws), old);
	}
	*dres = sres;
}

static struct virgl_hw_res *
qvws_res_create(struct virgl_winsys *vws, enum pipe_texture_target target, const void *map_front_private,
    uint32_t format, uint32_t bind, uint32_t width, uint32_t height, uint32_t depth, uint32_t array_size,
    uint32_t last_level, uint32_t nr_samples, uint32_t flags, uint32_t size)
{
	struct qvws *w = qvws(vws);
	(void)map_front_private;
	if (size == 0) {
		size = 4096;
	}
	struct virgl_hw_res *res = CALLOC_STRUCT(virgl_hw_res);
	if (res == NULL) {
		return NULL;
	}
	/* target format bind width height depth array_size last_level nr_samples flags backing */
	uint32_t s[11] = { (uint32_t)target, format, bind, width, height, depth, array_size, last_level,
		nr_samples, flags, size };
	uint64_t out[2] = { 0, 0 };
	if (call(w, SEL_RES_CREATE, NULL, 0, s, sizeof(s), out, 2, NULL, 0) != KERN_SUCCESS || out[0] == 0) {
		FREE(res);
		return NULL;
	}
	pipe_reference_init(&res->reference, 1);
	res->res_id = (uint32_t)out[0];
	res->slot = (uint32_t)out[1];
	res->size = size;
	return res;
}

/* A surface becomes a texture: the host resource is backed by the surface's own pages. */
static struct virgl_hw_res *
qvws_res_from_handle(struct virgl_winsys *vws, struct winsys_handle *whandle, struct pipe_resource *templ,
    uint32_t *plane, uint32_t *stride, uint32_t *plane_offset, uint64_t *modifier, uint32_t *blob_mem)
{
	struct qvws *w = qvws(vws);
	if (templ == NULL || whandle == NULL) {
		return NULL;
	}
	uint32_t id = whandle->handle;          /* the IOSurface id */
	IOSurfaceRef surf = IOSurfaceLookup(id);
	if (surf == NULL) {
		return NULL;
	}
	uint32_t vfmt = (uint32_t)pipe_to_virgl_format(templ->format);
	if (vfmt == 0) {
		CFRelease(surf);
		return NULL;
	}
	uint64_t in[7] = { id, (uint64_t)PIPE_TEXTURE_2D, vfmt, VIRGL_BIND_RENDER_TARGET | VIRGL_BIND_SAMPLER_VIEW,
		templ->width0, templ->height0, 0 };
	uint64_t out[6] = { 0 };
	if (call(w, SEL_RES_FROM_SURFACE, in, 7, NULL, 0, out, 6, NULL, 0) != KERN_SUCCESS || out[0] == 0) {
		CFRelease(surf);
		return NULL;
	}
	struct virgl_hw_res *res = CALLOC_STRUCT(virgl_hw_res);
	if (res == NULL) {
		call(w, SEL_RES_DESTROY, (uint64_t[]){ out[0] }, 1, NULL, 0, NULL, 0, NULL, 0);
		CFRelease(surf);
		return NULL;
	}
	pipe_reference_init(&res->reference, 1);
	res->res_id = (uint32_t)out[0];
	res->slot = (uint32_t)out[1];
	res->surface = surf;
	res->surf_stride = (uint32_t)out[2];
	res->surf_offset = (uint32_t)out[3];
	res->surf_w = (uint32_t)out[4];
	res->surf_h = (uint32_t)out[5];
	res->size = 0;
	*plane = 0;
	*stride = 0;
	*plane_offset = 0;
	*modifier = 0;
	*blob_mem = 0;
	return res;
}

static void *
qvws_res_map(struct virgl_winsys *vws, struct virgl_hw_res *res)
{
	struct qvws *w = qvws(vws);
	if (res->surface != NULL) {
		return IOSurfaceGetBaseAddress(res->surface);
	}
	if (res->map == NULL) {
		mach_vm_address_t addr = 0;
		mach_vm_size_t sz = 0;
		if (IOConnectMapMemory64(w->conn, res->slot, mach_task_self(), &addr, &sz, kIOMapAnywhere) != KERN_SUCCESS) {
			return NULL;
		}
		res->map = (void *)(uintptr_t)addr;
		res->map_size = (size_t)sz;
	}
	return res->map;
}

static void
qvws_res_wait(struct virgl_winsys *vws, struct virgl_hw_res *res)
{
	(void)vws;
	(void)res;
}

static bool
qvws_res_is_busy(struct virgl_winsys *vws, struct virgl_hw_res *res)
{
	(void)vws;
	(void)res;
	return false;
}

static int
ensure_attached(struct qvws *w, struct virgl_hw_res *res)
{
	if (res->attached) {
		return 0;
	}
	if (call(w, SEL_CTX_ATTACH, (uint64_t[]){ w->ctx, res->res_id }, 2, NULL, 0, NULL, 0, NULL, 0) != KERN_SUCCESS) {
		return -1;
	}
	res->attached = true;
	return 0;
}

static int
do_transfer(struct qvws *w, struct virgl_hw_res *res, const struct pipe_box *box, uint32_t stride,
    uint32_t layer_stride, uint32_t buf_offset, uint32_t level, uint32_t from_host)
{
	if (ensure_attached(w, res) != 0) {
		return -1;
	}
	/* dir ctx res x y z w h d level stride layer_stride offset_lo offset_hi */
	uint32_t s[14] = { from_host, w->ctx, res->res_id, (uint32_t)box->x, (uint32_t)box->y, (uint32_t)box->z,
		(uint32_t)box->width, (uint32_t)box->height, (uint32_t)box->depth, level, stride, layer_stride,
		buf_offset, 0 };
	return call(w, SEL_TRANSFER, NULL, 0, s, sizeof(s), NULL, 0, NULL, 0) == KERN_SUCCESS ? 0 : -1;
}

static int
qvws_transfer_put(struct virgl_winsys *vws, struct virgl_hw_res *res, const struct pipe_box *box,
    uint32_t stride, uint32_t layer_stride, uint32_t buf_offset, uint32_t level)
{
	return do_transfer(qvws(vws), res, box, stride, layer_stride, buf_offset, level, 0);
}

static int
qvws_transfer_get(struct virgl_winsys *vws, struct virgl_hw_res *res, const struct pipe_box *box,
    uint32_t stride, uint32_t layer_stride, uint32_t buf_offset, uint32_t level)
{
	return do_transfer(qvws(vws), res, box, stride, layer_stride, buf_offset, level, 1);
}

/* Copy between the host texture and the pages of the IOSurface it was imported from. */
void
virgl_qemuvm_hw_res_sync(struct virgl_hw_res *res, int from_host)
{
	if (g_ws == NULL || res == NULL || res->surface == NULL) {
		return;
	}
	struct pipe_box box = { .x = 0, .y = 0, .z = 0, .width = (int)res->surf_w, .height = (int)res->surf_h, .depth = 1 };
	do_transfer(g_ws, res, &box, res->surf_stride, 0, res->surf_offset, 0, from_host ? 1 : 0);
}

static struct virgl_cmd_buf *
qvws_cmd_buf_create(struct virgl_winsys *vws, uint32_t size)
{
	struct qvws_cmd_buf *cb = CALLOC_STRUCT(qvws_cmd_buf);
	if (cb == NULL) {
		return NULL;
	}
	cb->ws = qvws(vws);
	cb->base.buf = CALLOC(size, sizeof(uint32_t));
	cb->max_res = 256;
	cb->res = CALLOC(cb->max_res, sizeof(struct virgl_hw_res *));
	if (cb->base.buf == NULL || cb->res == NULL) {
		FREE(cb->base.buf);
		FREE(cb->res);
		FREE(cb);
		return NULL;
	}
	return &cb->base;
}

static void
release_all_res(struct qvws_cmd_buf *cb)
{
	for (unsigned i = 0; i < cb->nres; i++) {
		qvws_res_ref(&cb->ws->base, &cb->res[i], NULL);
	}
	cb->nres = 0;
}

static void
qvws_cmd_buf_destroy(struct virgl_cmd_buf *_cb)
{
	struct qvws_cmd_buf *cb = qvws_cb(_cb);
	release_all_res(cb);
	FREE(cb->res);
	FREE(cb->base.buf);
	FREE(cb);
}

static bool
qvws_res_is_referenced(struct virgl_winsys *vws, struct virgl_cmd_buf *_cb, struct virgl_hw_res *res)
{
	(void)vws;
	struct qvws_cmd_buf *cb = qvws_cb(_cb);
	for (unsigned i = 0; i < cb->nres; i++) {
		if (cb->res[i] == res) {
			return true;
		}
	}
	return false;
}

static void
qvws_emit_res(struct virgl_winsys *vws, struct virgl_cmd_buf *_cb, struct virgl_hw_res *res, bool write_buf)
{
	struct qvws_cmd_buf *cb = qvws_cb(_cb);
	if (write_buf) {
		cb->base.buf[cb->base.cdw++] = res->res_id;
	}
	if (qvws_res_is_referenced(vws, _cb, res)) {
		return;
	}
	if (cb->nres >= cb->max_res) {
		unsigned n = cb->max_res * 2;
		struct virgl_hw_res **p = REALLOC(cb->res, cb->max_res * sizeof(*p), n * sizeof(*p));
		if (p == NULL) {
			return;
		}
		memset(p + cb->max_res, 0, (n - cb->max_res) * sizeof(*p));
		cb->res = p;
		cb->max_res = n;
	}
	cb->res[cb->nres] = NULL;
	qvws_res_ref(vws, &cb->res[cb->nres], res);
	cb->nres++;
}

static int
qvws_submit_cmd(struct virgl_winsys *vws, struct virgl_cmd_buf *_cb, struct pipe_fence_handle **fence)
{
	struct qvws *w = qvws(vws);
	struct qvws_cmd_buf *cb = qvws_cb(_cb);
	int ret = 0;
	for (unsigned i = 0; i < cb->nres && ret == 0; i++) {
		ret = ensure_attached(w, cb->res[i]);
	}
	size_t bytes = (size_t)cb->base.cdw * 4;
	if (ret == 0 && bytes > 0) {
		if (bytes > QVWS_SUBMIT_MAX) {
			ret = -1;
		} else if (call(w, SEL_SUBMIT, (uint64_t[]){ w->ctx }, 1, cb->base.buf, bytes, NULL, 0, NULL, 0) != KERN_SUCCESS) {
			ret = -1;
		}
	}
	release_all_res(cb);
	cb->base.cdw = 0;
	if (fence != NULL) {
		*fence = NULL;
	}
	return ret;
}

static int
qvws_get_caps(struct virgl_winsys *vws, struct virgl_drm_caps *caps)
{
	struct qvws *w = qvws(vws);
	virgl_ws_fill_new_caps_defaults(caps);
	/* capset 2 (virgl v2) first, then capset 1 */
	const uint64_t ids[2][2] = { { 2, 2 }, { 1, 1 } };
	for (int i = 0; i < 2; i++) {
		uint64_t in[3] = { ids[i][0], ids[i][1], sizeof(caps->caps) };
		if (call(w, SEL_CAPSET, in, 3, NULL, 0, NULL, 0, &caps->caps, sizeof(caps->caps)) == KERN_SUCCESS) {
			return 0;
		}
	}
	return -1;
}

static struct pipe_fence_handle *
qvws_cs_create_fence(struct virgl_winsys *vws, int fd)
{
	(void)vws;
	(void)fd;
	return NULL;
}

static bool
qvws_fence_wait(struct virgl_winsys *vws, struct pipe_fence_handle *fence, uint64_t timeout)
{
	(void)vws;
	(void)fence;
	(void)timeout;
	return true;    /* every submit is already finished */
}

static void
qvws_fence_reference(struct virgl_winsys *vws, struct pipe_fence_handle **dst, struct pipe_fence_handle *src)
{
	(void)vws;
	(void)src;
	*dst = NULL;
}

static int
qvws_fence_get_fd(struct virgl_winsys *vws, struct pipe_fence_handle *fence)
{
	(void)vws;
	(void)fence;
	return -1;
}

static void
qvws_flush_frontbuffer(struct virgl_winsys *vws, struct virgl_cmd_buf *cb, struct virgl_hw_res *res,
    unsigned level, unsigned layer, void *winsys_drawable_handle, struct pipe_box *sub_box)
{
	(void)vws;
	(void)cb;
	(void)res;
	(void)level;
	(void)layer;
	(void)winsys_drawable_handle;
	(void)sub_box;
}

static bool
qvws_res_get_handle(struct virgl_winsys *vws, struct virgl_hw_res *res, uint32_t stride,
    struct winsys_handle *whandle)
{
	(void)vws;
	(void)res;
	(void)stride;
	(void)whandle;
	return false;
}

static void
qvws_res_set_type(struct virgl_winsys *vws, struct virgl_hw_res *res, uint32_t format, uint32_t bind,
    uint32_t width, uint32_t height, uint32_t usage, uint64_t modifier, uint32_t plane_count,
    const uint32_t *plane_strides, const uint32_t *plane_offsets)
{
	(void)vws;
	(void)res;
	(void)format;
	(void)bind;
	(void)width;
	(void)height;
	(void)usage;
	(void)modifier;
	(void)plane_count;
	(void)plane_strides;
	(void)plane_offsets;
}

static uint32_t
qvws_res_get_storage_size(struct virgl_winsys *vws, struct virgl_hw_res *res)
{
	(void)vws;
	return res->size;       /* 0 for an imported surface: Mesa then goes through staging resources */
}

struct virgl_winsys *
virgl_qemuvm_winsys_create(void)
{
	if (g_ws != NULL) {
		return &g_ws->base;
	}
	struct qvws *w = CALLOC_STRUCT(qvws);
	if (w == NULL) {
		return NULL;
	}
	io_service_t svc = IOServiceGetMatchingService(kIOMainPortDefault, IOServiceMatching("QemuVMVirtGPU"));
	if (svc == IO_OBJECT_NULL) {
		sweet_drm_log("qemuvmgl: no QemuVMVirtGPU service (boot without qemuvm_gpu?)\n");
		FREE(w);
		return NULL;
	}
	kern_return_t kr = IOServiceOpen(svc, mach_task_self(), 0, &w->conn);
	IOObjectRelease(svc);
	if (kr != KERN_SUCCESS) {
		sweet_drm_log("qemuvmgl: IOServiceOpen failed 0x%x\n", kr);
		FREE(w);
		return NULL;
	}
	pthread_mutex_init(&w->lock, NULL);
	uint64_t out[1] = { 0 };
	if (call(w, SEL_CTX_CREATE, NULL, 0, NULL, 0, out, 1, NULL, 0) != KERN_SUCCESS || out[0] == 0) {
		sweet_drm_log("qemuvmgl: context create failed\n");
		IOServiceClose(w->conn);
		pthread_mutex_destroy(&w->lock);
		FREE(w);
		return NULL;
	}
	w->ctx = (uint32_t)out[0];

	w->base.destroy = qvws_destroy;
	w->base.get_fd = qvws_get_fd;
	w->base.transfer_put = qvws_transfer_put;
	w->base.transfer_get = qvws_transfer_get;
	w->base.resource_create = qvws_res_create;
	w->base.resource_reference = qvws_res_ref;
	w->base.resource_create_from_handle = qvws_res_from_handle;
	w->base.resource_get_handle = qvws_res_get_handle;
	w->base.resource_set_type = qvws_res_set_type;
	w->base.resource_get_storage_size = qvws_res_get_storage_size;
	w->base.resource_map = qvws_res_map;
	w->base.resource_wait = qvws_res_wait;
	w->base.resource_is_busy = qvws_res_is_busy;
	w->base.cmd_buf_create = qvws_cmd_buf_create;
	w->base.cmd_buf_destroy = qvws_cmd_buf_destroy;
	w->base.submit_cmd = qvws_submit_cmd;
	w->base.emit_res = qvws_emit_res;
	w->base.res_is_referenced = qvws_res_is_referenced;
	w->base.get_caps = qvws_get_caps;
	w->base.cs_create_fence = qvws_cs_create_fence;
	w->base.fence_wait = qvws_fence_wait;
	w->base.fence_reference = qvws_fence_reference;
	w->base.fence_get_fd = qvws_fence_get_fd;
	w->base.flush_frontbuffer = qvws_flush_frontbuffer;
	w->base.supports_fences = 0;
	w->base.supports_encoded_transfers = 0;
	w->base.supports_coherent = 0;
	g_ws = w;
	return &w->base;
}
