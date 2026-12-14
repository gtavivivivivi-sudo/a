/*
 * Virtual Wi-Fi radio with a host-editable list of networks, for the Arm
 * virt machine. The guest only reads; the host adds, removes and changes
 * networks at run time (GTK "Wi-Fi" window, or QMP qom-set).
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 *
 * 32-bit little-endian registers:
 *   00 ID       "VWIF"
 *   04 RADIO    1 when the host has the radio on (otherwise COUNT reads 0)
 *   08 COUNT    number of visible networks
 *   0c GEN      increases on every host change; guest rescans when it moves
 *   10 IRQ_STATUS  bit 0: list changed; write 1 to clear
 *   14 IRQ_ENABLE  bit 0; cleared by reset
 *   18 INDEX    guest writes which network the window below shows
 *   1c SECURITY 0 open, 1 WEP, 2 WPA2, 3 WPA3
 *   20 CHANNEL
 *   24 RSSI     signed dBm, -100..-20
 *   28 SSID_LEN
 *   2c BARS     0..4, derived from RSSI
 *   30 BSSID_LO, 34 BSSID_HI (low 16 bits)
 *   40..5f SSID bytes, not NUL-terminated
 * All window registers read 0 when INDEX >= COUNT.
 *
 * Host side QOM properties:
 *   "radio" (bool)
 *   "networks" (string): one network per line, "ssid\tsecurity\tchannel\trssi".
 *   Setting it replaces the whole list; bad lines are skipped.
 */
#include "qemu/osdep.h"
#include "qemu/log.h"
#include "qemu/module.h"
#include "qemu/cutils.h"
#include "qapi/error.h"
#include "qom/object.h"
#include "hw/core/irq.h"
#include "hw/core/sysbus.h"
#include "migration/vmstate.h"

#define TYPE_VIRT_WIFI "virt-wifi"
OBJECT_DECLARE_SIMPLE_TYPE(VirtWifiState, VIRT_WIFI)

#define VIRT_WIFI_ID    0x56574946
#define MAX_NETS        16
#define SSID_MAX        32
#define RSSI_MIN        (-100)
#define RSSI_MAX        (-20)
#define IRQ_CHANGED     1u

typedef struct VirtWifiNet {
    uint8_t ssid_len;
    uint8_t ssid[SSID_MAX];
    uint8_t security;
    uint8_t pad;
    uint16_t channel;
    int32_t rssi;
} VirtWifiNet;

struct VirtWifiState {
    SysBusDevice parent_obj;
    MemoryRegion iomem;
    qemu_irq irq;
    bool radio;
    uint32_t count;
    uint32_t gen;
    uint32_t index;
    uint32_t irq_status;
    uint32_t irq_enable;
    VirtWifiNet nets[MAX_NETS];
};

static void virt_wifi_update_irq(VirtWifiState *s)
{
    qemu_set_irq(s->irq, !!(s->irq_status & s->irq_enable & IRQ_CHANGED));
}

static void virt_wifi_changed(VirtWifiState *s)
{
    s->gen++;
    s->irq_status |= IRQ_CHANGED;
    virt_wifi_update_irq(s);
}

static uint32_t visible(VirtWifiState *s)
{
    return s->radio ? s->count : 0;
}

static unsigned bars(int rssi)
{
    return rssi >= -55 ? 4 : rssi >= -65 ? 3 : rssi >= -75 ? 2 :
           rssi >= -85 ? 1 : 0;
}

static uint64_t bssid(const VirtWifiNet *n)
{
    uint64_t h = 1469598103934665603ULL;
    unsigned i;

    for (i = 0; i < n->ssid_len; i++) {
        h = (h ^ n->ssid[i]) * 1099511628211ULL;
    }
    h &= 0xffffffffffffULL;
    /* locally administered, unicast */
    return (h & ~0x010000000000ULL) | 0x020000000000ULL;
}

static uint64_t virt_wifi_read(void *opaque, hwaddr addr, unsigned size)
{
    VirtWifiState *s = opaque;
    const VirtWifiNet *n = s->index < visible(s) ? &s->nets[s->index] : NULL;

    switch (addr) {
    case 0x00: return VIRT_WIFI_ID;
    case 0x04: return s->radio;
    case 0x08: return visible(s);
    case 0x0c: return s->gen;
    case 0x10: return s->irq_status;
    case 0x14: return s->irq_enable;
    case 0x18: return s->index;
    case 0x1c: return n ? n->security : 0;
    case 0x20: return n ? n->channel : 0;
    case 0x24: return n ? (uint32_t)n->rssi : 0;
    case 0x28: return n ? n->ssid_len : 0;
    case 0x2c: return n ? bars(n->rssi) : 0;
    case 0x30: return n ? (uint32_t)bssid(n) : 0;
    case 0x34: return n ? (uint32_t)(bssid(n) >> 32) : 0;
    }
    if (addr >= 0x40 && addr < 0x40 + SSID_MAX) {
        uint32_t v = 0;
        unsigned i;

        for (i = 0; n && i < 4; i++) {
            v |= (uint32_t)n->ssid[addr - 0x40 + i] << (8 * i);
        }
        return v;
    }
    qemu_log_mask(LOG_GUEST_ERROR, "virt-wifi: bad read 0x%" HWADDR_PRIx "\n",
                  addr);
    return 0;
}

static void virt_wifi_write(void *opaque, hwaddr addr, uint64_t val,
                            unsigned size)
{
    VirtWifiState *s = opaque;

    switch (addr) {
    case 0x10:
        s->irq_status &= ~val;
        virt_wifi_update_irq(s);
        return;
    case 0x14:
        s->irq_enable = val & IRQ_CHANGED;
        virt_wifi_update_irq(s);
        return;
    case 0x18:
        s->index = val;
        return;
    }
    qemu_log_mask(LOG_GUEST_ERROR, "virt-wifi: bad write 0x%" HWADDR_PRIx "\n",
                  addr);
}

static const MemoryRegionOps virt_wifi_ops = {
    .read = virt_wifi_read,
    .write = virt_wifi_write,
    .endianness = DEVICE_LITTLE_ENDIAN,
    .valid = { .min_access_size = 4, .max_access_size = 4 },
};

static bool virt_wifi_get_radio(Object *obj, Error **errp)
{
    return VIRT_WIFI(obj)->radio;
}

static void virt_wifi_set_radio(Object *obj, bool value, Error **errp)
{
    VirtWifiState *s = VIRT_WIFI(obj);

    if (s->radio != value) {
        s->radio = value;
        virt_wifi_changed(s);
    }
}

static char *virt_wifi_get_networks(Object *obj, Error **errp)
{
    VirtWifiState *s = VIRT_WIFI(obj);
    GString *out = g_string_new("");
    unsigned i;

    for (i = 0; i < s->count; i++) {
        const VirtWifiNet *n = &s->nets[i];

        g_string_append_printf(out, "%.*s\t%u\t%u\t%d\n", n->ssid_len,
                               (const char *)n->ssid, n->security,
                               n->channel, n->rssi);
    }
    return g_string_free(out, FALSE);
}

static void virt_wifi_set_networks(Object *obj, const char *value,
                                   Error **errp)
{
    VirtWifiState *s = VIRT_WIFI(obj);
    g_auto(GStrv) lines = g_strsplit(value, "\n", -1);
    unsigned i, count = 0;

    memset(s->nets, 0, sizeof(s->nets));
    for (i = 0; lines[i] && count < MAX_NETS; i++) {
        g_auto(GStrv) f = g_strsplit(lines[i], "\t", 4);
        VirtWifiNet *n = &s->nets[count];
        int64_t sec, ch, rssi;

        if (g_strv_length(f) != 4 || !f[0][0] || strlen(f[0]) > SSID_MAX ||
            qemu_strtoi64(f[1], NULL, 10, &sec) || sec < 0 || sec > 3 ||
            qemu_strtoi64(f[2], NULL, 10, &ch) || ch < 1 || ch > 165 ||
            qemu_strtoi64(f[3], NULL, 10, &rssi)) {
            continue;
        }
        n->ssid_len = strlen(f[0]);
        memcpy(n->ssid, f[0], n->ssid_len);
        n->security = sec;
        n->channel = ch;
        n->rssi = MAX(RSSI_MIN, MIN(RSSI_MAX, rssi));
        count++;
    }
    s->count = count;
    virt_wifi_changed(s);
}

static void virt_wifi_init(Object *obj)
{
    VirtWifiState *s = VIRT_WIFI(obj);

    memory_region_init_io(&s->iomem, obj, &virt_wifi_ops, s, TYPE_VIRT_WIFI,
                          0x1000);
    sysbus_init_mmio(SYS_BUS_DEVICE(obj), &s->iomem);
    sysbus_init_irq(SYS_BUS_DEVICE(obj), &s->irq);
    s->radio = true;
    object_property_add_bool(obj, "radio", virt_wifi_get_radio,
                             virt_wifi_set_radio);
    object_property_add_str(obj, "networks", virt_wifi_get_networks,
                            virt_wifi_set_networks);
}

/* The list is a host setting and survives guest reset */
static void virt_wifi_reset(DeviceState *dev)
{
    VirtWifiState *s = VIRT_WIFI(dev);

    s->index = 0;
    s->irq_status = 0;
    s->irq_enable = 0;
    virt_wifi_update_irq(s);
}

static int virt_wifi_post_load(void *opaque, int version_id)
{
    virt_wifi_update_irq(opaque);
    return 0;
}

static const VMStateDescription vmstate_virt_wifi_net = {
    .name = "virt-wifi-net",
    .version_id = 1,
    .minimum_version_id = 1,
    .fields = (const VMStateField[]) {
        VMSTATE_UINT8(ssid_len, VirtWifiNet),
        VMSTATE_UINT8_ARRAY(ssid, VirtWifiNet, SSID_MAX),
        VMSTATE_UINT8(security, VirtWifiNet),
        VMSTATE_UINT16(channel, VirtWifiNet),
        VMSTATE_INT32(rssi, VirtWifiNet),
        VMSTATE_END_OF_LIST()
    },
};

static const VMStateDescription vmstate_virt_wifi = {
    .name = TYPE_VIRT_WIFI,
    .version_id = 1,
    .minimum_version_id = 1,
    .post_load = virt_wifi_post_load,
    .fields = (const VMStateField[]) {
        VMSTATE_BOOL(radio, VirtWifiState),
        VMSTATE_UINT32(count, VirtWifiState),
        VMSTATE_UINT32(gen, VirtWifiState),
        VMSTATE_UINT32(index, VirtWifiState),
        VMSTATE_UINT32(irq_status, VirtWifiState),
        VMSTATE_UINT32(irq_enable, VirtWifiState),
        VMSTATE_STRUCT_ARRAY(nets, VirtWifiState, MAX_NETS, 1,
                             vmstate_virt_wifi_net, VirtWifiNet),
        VMSTATE_END_OF_LIST()
    },
};

static void virt_wifi_class_init(ObjectClass *klass, const void *data)
{
    DeviceClass *dc = DEVICE_CLASS(klass);

    dc->vmsd = &vmstate_virt_wifi;
    device_class_set_legacy_reset(dc, virt_wifi_reset);
    dc->user_creatable = false;
}

static const TypeInfo virt_wifi_info = {
    .name = TYPE_VIRT_WIFI,
    .parent = TYPE_SYS_BUS_DEVICE,
    .instance_size = sizeof(VirtWifiState),
    .instance_init = virt_wifi_init,
    .class_init = virt_wifi_class_init,
};

static void virt_wifi_register_types(void)
{
    type_register_static(&virt_wifi_info);
}

type_init(virt_wifi_register_types)
