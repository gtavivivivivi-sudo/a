/*
 * Virtual battery and backlight for the Arm virt machine.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 *
 * 32-bit registers. Guest may write BRIGHTNESS, IRQ_STATUS and IRQ_ENABLE.
 * The interrupt (level, high) is raised while a change made on the host side
 * is unacknowledged and the guest enabled it, so the guest need not poll.
 * The host changes values through QOM properties (QMP qom-set, Cocoa window).
 *
 * "charger" (bool) plugs the charger in and out; it is a view of "status".
 * "realistic" (bool, default off) makes the charge move by itself, 1% at a
 * time after a random interval of virtual time.
 */
#include "qemu/osdep.h"
#include "qemu/log.h"
#include "qemu/module.h"
#include "qemu/timer.h"
#include "qapi/error.h"
#include "qapi/visitor.h"
#include "qom/object.h"
#include "hw/core/irq.h"
#include "hw/core/sysbus.h"
#include "migration/vmstate.h"

#define TYPE_VIRT_POWER "virt-power"
OBJECT_DECLARE_SIMPLE_TYPE(VirtPowerState, VIRT_POWER)

#define REG_ID          0x00 /* "VPWR" */
#define REG_PERCENT     0x04
#define REG_STATUS      0x08 /* 0 discharging, 1 charging, 2 full, 3 idle */
#define REG_HEALTH      0x0c /* full capacity, percent of design */
#define REG_DESIGN_MAH  0x10
#define REG_FULL_MAH    0x14
#define REG_NOW_MAH     0x18
#define REG_BRIGHTNESS  0x1c /* percent, guest read/write */
#define REG_IRQ_STATUS  0x20 /* bit 0: changed by the host; write 1 to clear */
#define REG_IRQ_ENABLE  0x24 /* bit 0; cleared by reset */
#define VIRT_POWER_ID   0x56505752
#define IRQ_CHANGED     1u

#define STATUS_DISCHARGING  0
#define STATUS_CHARGING     1
#define STATUS_FULL         2

/* Realistic mode: seconds between two 1% steps, both ends included */
#define DRAIN_MIN_S         60
#define DRAIN_MAX_S         180
#define CHARGE_MIN_S        30
#define CHARGE_MAX_S        60
/* Charging slows down from this level, as real lithium batteries do */
#define SLOW_CHARGE_FROM    80
#define SLOW_CHARGE_MIN_S   60
#define SLOW_CHARGE_MAX_S   180

struct VirtPowerState {
    SysBusDevice parent_obj;
    MemoryRegion iomem;
    uint32_t percent;
    uint32_t status;
    uint32_t health;
    uint32_t design_mah;
    uint32_t brightness;
    bool realistic;
    QEMUTimer *timer;
    qemu_irq irq;
    uint32_t irq_status;
    uint32_t irq_enable;
};

typedef struct VirtPowerProp {
    const char *name;
    size_t offset;
    uint32_t min, max, def;
} VirtPowerProp;

#define PROP(n, f, lo, hi, d) { n, offsetof(VirtPowerState, f), lo, hi, d }
static const VirtPowerProp virt_power_props[] = {
    PROP("percent",    percent,    0, 100,    100),
    PROP("status",     status,     0, 3,      0),
    PROP("health",     health,     1, 100,    100),
    PROP("design-mah", design_mah, 1, 100000, 8000),
    PROP("brightness", brightness, 0, 100,    100),
};

static uint32_t *virt_power_field(VirtPowerState *s, const VirtPowerProp *p)
{
    return (uint32_t *)((char *)s + p->offset);
}

static uint32_t virt_power_full_mah(VirtPowerState *s)
{
    return (uint64_t)s->design_mah * s->health / 100;
}

static void virt_power_update_irq(VirtPowerState *s)
{
    qemu_set_irq(s->irq, (s->irq_status & s->irq_enable) != 0);
}

/* A value the guest can read was changed by the host */
static void virt_power_changed(VirtPowerState *s)
{
    s->irq_status |= IRQ_CHANGED;
    virt_power_update_irq(s);
}

/* Schedule the next 1% step for the current direction */
static void virt_power_arm(VirtPowerState *s)
{
    int lo = DRAIN_MIN_S, hi = DRAIN_MAX_S;

    if (!s->realistic) {
        timer_del(s->timer);
        return;
    }
    if (s->status != STATUS_DISCHARGING) {
        bool slow = s->percent >= SLOW_CHARGE_FROM;

        lo = slow ? SLOW_CHARGE_MIN_S : CHARGE_MIN_S;
        hi = slow ? SLOW_CHARGE_MAX_S : CHARGE_MAX_S;
    }
    timer_mod(s->timer, qemu_clock_get_ms(QEMU_CLOCK_VIRTUAL) +
              g_random_int_range(lo * 1000, hi * 1000 + 1));
}

static void virt_power_tick(void *opaque)
{
    VirtPowerState *s = opaque;
    uint32_t percent = s->percent, status = s->status;

    switch (s->status) {
    case STATUS_DISCHARGING:
        if (s->percent > 0) {
            s->percent--;
        }
        break;
    case STATUS_CHARGING:
        if (s->percent < 100) {
            s->percent++;
        }
        if (s->percent == 100) {
            s->status = STATUS_FULL;
        }
        break;
    case STATUS_FULL:
        /* the level was lowered by hand while plugged in */
        if (s->percent < 100) {
            s->status = STATUS_CHARGING;
        }
        break;
    default: /* idle: plugged in, not charging */
        break;
    }
    if (s->percent != percent || s->status != status) {
        virt_power_changed(s);
    }
    virt_power_arm(s);
}

static bool virt_power_get_realistic(Object *obj, Error **errp)
{
    return VIRT_POWER(obj)->realistic;
}

static void virt_power_set_realistic(Object *obj, bool value, Error **errp)
{
    VirtPowerState *s = VIRT_POWER(obj);

    if (s->realistic != value) {
        s->realistic = value;
        virt_power_arm(s);
    }
}

static bool virt_power_get_charger(Object *obj, Error **errp)
{
    return VIRT_POWER(obj)->status != STATUS_DISCHARGING;
}

static void virt_power_set_charger(Object *obj, bool value, Error **errp)
{
    VirtPowerState *s = VIRT_POWER(obj);

    if (value == virt_power_get_charger(obj, errp)) {
        return;
    }
    if (!value) {
        s->status = STATUS_DISCHARGING;
    } else {
        s->status = s->percent == 100 ? STATUS_FULL : STATUS_CHARGING;
    }
    virt_power_changed(s);
    virt_power_arm(s);
}

static uint64_t virt_power_read(void *opaque, hwaddr addr, unsigned size)
{
    VirtPowerState *s = opaque;

    switch (addr) {
    case REG_ID:
        return VIRT_POWER_ID;
    case REG_PERCENT:
        return s->percent;
    case REG_STATUS:
        return s->status;
    case REG_HEALTH:
        return s->health;
    case REG_DESIGN_MAH:
        return s->design_mah;
    case REG_FULL_MAH:
        return virt_power_full_mah(s);
    case REG_NOW_MAH:
        return (uint64_t)virt_power_full_mah(s) * s->percent / 100;
    case REG_BRIGHTNESS:
        return s->brightness;
    case REG_IRQ_STATUS:
        return s->irq_status;
    case REG_IRQ_ENABLE:
        return s->irq_enable;
    default:
        qemu_log_mask(LOG_GUEST_ERROR, "virt-power: bad read 0x%" HWADDR_PRIx
                      "\n", addr);
        return 0;
    }
}

static void virt_power_write(void *opaque, hwaddr addr, uint64_t val,
                             unsigned size)
{
    VirtPowerState *s = opaque;

    switch (addr) {
    case REG_BRIGHTNESS:
        s->brightness = MIN(val, 100);
        return;
    case REG_IRQ_STATUS:
        s->irq_status &= ~val;
        virt_power_update_irq(s);
        return;
    case REG_IRQ_ENABLE:
        s->irq_enable = val & IRQ_CHANGED;
        virt_power_update_irq(s);
        return;
    }
    qemu_log_mask(LOG_GUEST_ERROR, "virt-power: bad write 0x%" HWADDR_PRIx
                  "\n", addr);
}

static const MemoryRegionOps virt_power_ops = {
    .read = virt_power_read,
    .write = virt_power_write,
    .endianness = DEVICE_LITTLE_ENDIAN,
    .valid = { .min_access_size = 4, .max_access_size = 4 },
};

static void virt_power_get(Object *obj, Visitor *v, const char *name,
                           void *opaque, Error **errp)
{
    uint32_t value = *virt_power_field(VIRT_POWER(obj), opaque);

    visit_type_uint32(v, name, &value, errp);
}

static void virt_power_set(Object *obj, Visitor *v, const char *name,
                           void *opaque, Error **errp)
{
    const VirtPowerProp *p = opaque;
    uint32_t value;

    if (!visit_type_uint32(v, name, &value, errp)) {
        return;
    }
    if (value < p->min || value > p->max) {
        error_setg(errp, "%s must be in range %u..%u", name, p->min, p->max);
        return;
    }
    VirtPowerState *s = VIRT_POWER(obj);
    uint32_t *field = virt_power_field(s, p);

    if (*field == value) {
        return;
    }
    *field = value;
    virt_power_changed(s);
    /* A new status changes the direction: start a new interval */
    if (field == &s->status) {
        virt_power_arm(s);
    }
}

static void virt_power_init(Object *obj)
{
    VirtPowerState *s = VIRT_POWER(obj);
    int i;

    sysbus_init_irq(SYS_BUS_DEVICE(obj), &s->irq);

    memory_region_init_io(&s->iomem, obj, &virt_power_ops, s,
                          TYPE_VIRT_POWER, 0x1000);
    sysbus_init_mmio(SYS_BUS_DEVICE(obj), &s->iomem);

    /* Host settings survive guest reset, see virt_power_reset() */
    for (i = 0; i < ARRAY_SIZE(virt_power_props); i++) {
        const VirtPowerProp *p = &virt_power_props[i];

        *virt_power_field(s, p) = p->def;
        object_property_add(obj, p->name, "uint32", virt_power_get,
                            virt_power_set, NULL, (void *)p);
    }
    s->timer = timer_new_ms(QEMU_CLOCK_VIRTUAL, virt_power_tick, s);
    object_property_add_bool(obj, "realistic", virt_power_get_realistic,
                             virt_power_set_realistic);
    object_property_add_bool(obj, "charger", virt_power_get_charger,
                             virt_power_set_charger);
}

static void virt_power_finalize(Object *obj)
{
    timer_free(VIRT_POWER(obj)->timer);
}

/* Host settings survive guest reset; only the interrupt state is the guest's */
static void virt_power_reset(DeviceState *dev)
{
    VirtPowerState *s = VIRT_POWER(dev);

    s->irq_status = 0;
    s->irq_enable = 0;
    virt_power_update_irq(s);
}

static int virt_power_post_load(void *opaque, int version_id)
{
    virt_power_update_irq(opaque);
    virt_power_arm(opaque);
    return 0;
}

static const VMStateDescription vmstate_virt_power = {
    .name = TYPE_VIRT_POWER,
    .version_id = 2,
    .minimum_version_id = 1,
    .post_load = virt_power_post_load,
    .fields = (const VMStateField[]) {
        VMSTATE_UINT32(percent, VirtPowerState),
        VMSTATE_UINT32(status, VirtPowerState),
        VMSTATE_UINT32(health, VirtPowerState),
        VMSTATE_UINT32(design_mah, VirtPowerState),
        VMSTATE_UINT32(brightness, VirtPowerState),
        VMSTATE_BOOL_V(realistic, VirtPowerState, 2),
        VMSTATE_UINT32_V(irq_status, VirtPowerState, 2),
        VMSTATE_UINT32_V(irq_enable, VirtPowerState, 2),
        VMSTATE_END_OF_LIST()
    },
};

static void virt_power_class_init(ObjectClass *klass, const void *data)
{
    DeviceClass *dc = DEVICE_CLASS(klass);

    dc->vmsd = &vmstate_virt_power;
    device_class_set_legacy_reset(dc, virt_power_reset);
    dc->user_creatable = false;
}

static const TypeInfo virt_power_info = {
    .name = TYPE_VIRT_POWER,
    .parent = TYPE_SYS_BUS_DEVICE,
    .instance_size = sizeof(VirtPowerState),
    .instance_init = virt_power_init,
    .instance_finalize = virt_power_finalize,
    .class_init = virt_power_class_init,
};

static void virt_power_register_types(void)
{
    type_register_static(&virt_power_info);
}

type_init(virt_power_register_types)
