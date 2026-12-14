/*
 * QEMUVM Touch Device (version 2)
 *
 * MMIO touch + button controller for the QEMUVM XNU kernel. Events (touch
 * down/move/up and Home/Power/Volume keys) go into a FIFO; the IRQ line is
 * level-high while the FIFO is not empty, so a slow guest never loses an edge.
 */

#ifndef HW_INPUT_TOUCH_H
#define HW_INPUT_TOUCH_H

#include "hw/core/sysbus.h"
#include "qom/object.h"

#define TYPE_QEMUVM_TOUCH "qemuvm-touch"
OBJECT_DECLARE_SIMPLE_TYPE(QemuVMTouchState, QEMUVM_TOUCH)

/* Registers (32-bit access only). The guest reads the head event, then writes POP. */
#define TOUCH_REG_X       0x00 /* last touch x, framebuffer pixels (v1 compatible) */
#define TOUCH_REG_Y       0x04 /* last touch y (v1 compatible) */
#define TOUCH_REG_STATE   0x08 /* 1 while a finger is down (v1 compatible) */
#define TOUCH_REG_COUNT   0x0C /* events waiting in the FIFO */
#define TOUCH_REG_EV_TYPE 0x10 /* head event: TOUCH_EV_* (0 = FIFO empty) */
#define TOUCH_REG_EV_A    0x14 /* touch: x, key: TOUCH_KEY_* */
#define TOUCH_REG_EV_B    0x18 /* touch: y, key: 1 = down, 0 = up */
#define TOUCH_REG_EV_C    0x1C /* touch: TOUCH_ST_*, key: 0 */
#define TOUCH_REG_POP     0x20 /* write: drop the head event */
#define TOUCH_REG_VERSION 0x24 /* reads 2 */
#define TOUCH_REG_MAX     0x28

#define TOUCH_EV_NONE  0
#define TOUCH_EV_TOUCH 1
#define TOUCH_EV_KEY   2

#define TOUCH_ST_UP    0
#define TOUCH_ST_DOWN  1
#define TOUCH_ST_MOVE  2

#define TOUCH_KEY_HOME     1
#define TOUCH_KEY_POWER    2
#define TOUCH_KEY_VOLUP    3
#define TOUCH_KEY_VOLDOWN  4

#define TOUCH_FIFO_LEN 256

typedef struct QemuVMTouchEvent {
    uint32_t type;
    uint32_t a;
    uint32_t b;
    uint32_t c;
} QemuVMTouchEvent;

struct QemuVMTouchState {
    SysBusDevice parent_obj;
    MemoryRegion iomem;
    qemu_irq irq;

    uint32_t x;
    uint32_t y;
    uint32_t state;
    QemuVMTouchEvent fifo[TOUCH_FIFO_LEN];
    uint32_t head;
    uint32_t count;
};

/* Called from the GTK display (ui/gtk.c, ui/gtk-frame.c) */
void qemuvm_touch_down(int x, int y);
void qemuvm_touch_move(int x, int y);
void qemuvm_touch_up(int x, int y);
void qemuvm_touch_key(int key, bool down);
/* Old v1 entry point: state 1 = down, 0 = up (or hover when no finger is down). */
void qemuvm_touch_update(int x, int y, int state);

#endif /* HW_INPUT_TOUCH_H */
