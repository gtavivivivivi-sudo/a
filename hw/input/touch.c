/*
 * QEMUVM Touch Device (version 2), see hw/input/touch.h
 */

#include "qemu/osdep.h"
#include "hw/input/touch.h"
#include "hw/core/irq.h"
#include "hw/core/qdev.h"
#include "migration/vmstate.h"
#include "qemu/log.h"

static QemuVMTouchState *global_touch_state;

static void touch_update_irq(QemuVMTouchState *s)
{
    qemu_set_irq(s->irq, s->count > 0);
}

static void touch_push(QemuVMTouchState *s, QemuVMTouchEvent ev)
{
    if (s->count >= TOUCH_FIFO_LEN) {
        /* drop the oldest move first, otherwise the oldest event */
        s->head = (s->head + 1) % TOUCH_FIFO_LEN;
        s->count--;
    }
    s->fifo[(s->head + s->count) % TOUCH_FIFO_LEN] = ev;
    s->count++;
    touch_update_irq(s);
}

static void touch_push_touch(QemuVMTouchState *s, int x, int y, uint32_t st)
{
    QemuVMTouchEvent ev = { TOUCH_EV_TOUCH, MAX(x, 0), MAX(y, 0), st };

    if (st != TOUCH_ST_MOVE) {
        fprintf(stderr, "qemuvm-touch: %s x=%d y=%d queued=%d\n",
                st == TOUCH_ST_DOWN ? "down" : "up", x, y, (int)s->count);
    }

    if (st == TOUCH_ST_MOVE && s->count >= 2) {
        /* merge a move into a waiting move (never the head: the guest may be reading it) */
        QemuVMTouchEvent *tail = &s->fifo[(s->head + s->count - 1) % TOUCH_FIFO_LEN];
        if (tail->type == TOUCH_EV_TOUCH && tail->c == TOUCH_ST_MOVE) {
            tail->a = ev.a;
            tail->b = ev.b;
            return;
        }
    }
    touch_push(s, ev);
}

static uint64_t qemuvm_touch_read(void *opaque, hwaddr offset, unsigned size)
{
    QemuVMTouchState *s = QEMUVM_TOUCH(opaque);
    const QemuVMTouchEvent *h = s->count ? &s->fifo[s->head] : NULL;

    switch (offset) {
    case TOUCH_REG_X:       return s->x;
    case TOUCH_REG_Y:       return s->y;
    case TOUCH_REG_STATE:   return s->state;
    case TOUCH_REG_COUNT:   return s->count;
    case TOUCH_REG_EV_TYPE: return h ? h->type : TOUCH_EV_NONE;
    case TOUCH_REG_EV_A:    return h ? h->a : 0;
    case TOUCH_REG_EV_B:    return h ? h->b : 0;
    case TOUCH_REG_EV_C:    return h ? h->c : 0;
    case TOUCH_REG_VERSION: return 2;
    default:
        qemu_log_mask(LOG_GUEST_ERROR, "%s: bad offset 0x%" HWADDR_PRIx "\n",
                      __func__, offset);
        return 0;
    }
}

static void qemuvm_touch_write(void *opaque, hwaddr offset, uint64_t val,
                               unsigned size)
{
    QemuVMTouchState *s = QEMUVM_TOUCH(opaque);

    if (offset == TOUCH_REG_POP) {
        if (s->count) {
            s->head = (s->head + 1) % TOUCH_FIFO_LEN;
            s->count--;
        }
        touch_update_irq(s);
        return;
    }
    qemu_log_mask(LOG_GUEST_ERROR, "%s: bad offset 0x%" HWADDR_PRIx "\n",
                  __func__, offset);
}

static const MemoryRegionOps qemuvm_touch_ops = {
    .read = qemuvm_touch_read,
    .write = qemuvm_touch_write,
    .endianness = DEVICE_NATIVE_ENDIAN,
    .valid.min_access_size = 4,
    .valid.max_access_size = 4,
};

void qemuvm_touch_down(int x, int y)
{
    fprintf(stderr, "qemuvm-touch: down() x=%d y=%d device=%s\n", x, y, global_touch_state ? "yes" : "NO");
    QemuVMTouchState *s = global_touch_state;

    if (!s) {
        return;
    }
    s->x = MAX(x, 0);
    s->y = MAX(y, 0);
    s->state = 1;
    touch_push_touch(s, x, y, TOUCH_ST_DOWN);
}

void qemuvm_touch_move(int x, int y)
{
    QemuVMTouchState *s = global_touch_state;

    if (!s) {
        return;
    }
    s->x = MAX(x, 0);
    s->y = MAX(y, 0);
    if (s->state) {
        touch_push_touch(s, x, y, TOUCH_ST_MOVE);
    }
}

void qemuvm_touch_up(int x, int y)
{
    QemuVMTouchState *s = global_touch_state;

    if (!s || !s->state) {
        return;
    }
    s->x = MAX(x, 0);
    s->y = MAX(y, 0);
    s->state = 0;
    touch_push_touch(s, x, y, TOUCH_ST_UP);
}

void qemuvm_touch_key(int key, bool down)
{
    QemuVMTouchState *s = global_touch_state;
    QemuVMTouchEvent ev = { TOUCH_EV_KEY, key, down ? 1 : 0, 0 };

    if (s) {
        touch_push(s, ev);
    }
}

void qemuvm_touch_update(int x, int y, int state)
{
    if (state) {
        qemuvm_touch_down(x, y);
    } else if (global_touch_state && global_touch_state->state) {
        qemuvm_touch_up(x, y);
    } else if (global_touch_state) {
        global_touch_state->x = MAX(x, 0);
        global_touch_state->y = MAX(y, 0);
    }
}

static void qemuvm_touch_reset(DeviceState *dev)
{
    QemuVMTouchState *s = QEMUVM_TOUCH(dev);

    s->head = 0;
    s->count = 0;
    s->state = 0;
    touch_update_irq(s);
}

static void qemuvm_touch_realize(DeviceState *dev, Error **errp)
{
    QemuVMTouchState *s = QEMUVM_TOUCH(dev);
    SysBusDevice *sbd = SYS_BUS_DEVICE(dev);

    global_touch_state = s;

    memory_region_init_io(&s->iomem, OBJECT(s), &qemuvm_touch_ops, s,
                          TYPE_QEMUVM_TOUCH, TOUCH_REG_MAX);
    sysbus_init_mmio(sbd, &s->iomem);
    sysbus_init_irq(sbd, &s->irq);
}

static void qemuvm_touch_class_init(ObjectClass *klass, const void *data)
{
    DeviceClass *dc = DEVICE_CLASS(klass);

    dc->realize = qemuvm_touch_realize;
    device_class_set_legacy_reset(dc, qemuvm_touch_reset);
    dc->user_creatable = true;
}

static const TypeInfo qemuvm_touch_info = {
    .name          = TYPE_QEMUVM_TOUCH,
    .parent        = TYPE_SYS_BUS_DEVICE,
    .instance_size = sizeof(QemuVMTouchState),
    .class_init    = qemuvm_touch_class_init,
};

static void qemuvm_touch_register_types(void)
{
    type_register_static(&qemuvm_touch_info);
}

type_init(qemuvm_touch_register_types)
