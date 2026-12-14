/*
 * Cocoa settings window and screen dimming for the virt-power device.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later
 */
#include "qemu/osdep.h"
#include "qapi/error.h"
#include "qemu/error-report.h"
#include "qemu/main-loop.h"
#include "qom/object.h"

#import <Cocoa/Cocoa.h>
#import <QuartzCore/QuartzCore.h>

#include "cocoa-power.h"

/* Darkest overlay, so the screen stays barely visible at 0% */
#define MAX_DIM 0.9
#define NROWS   4

typedef struct {
    const char *prop;
    NSString *label;
    int min, max, step;
} PowerRow;

static const PowerRow rows[NROWS] = {
    { "percent",    @"Заряд, %",                0, 100,    1 },
    { "health",     @"Ёмкость от заводской, %", 1, 100,    1 },
    { "design-mah", @"Заводская ёмкость, мА·ч", 1, 100000, 100 },
    { "brightness", @"Яркость, %",              0, 100,    1 },
};

static Object *power;

/* The Cocoa thread does not hold the BQL, QOM access needs it */
static unsigned power_get(const char *prop)
{
    bool locked = bql_locked();
    unsigned value;

    if (!locked) {
        bql_lock();
    }
    value = object_property_get_uint(power, prop, &error_abort);
    if (!locked) {
        bql_unlock();
    }
    return value;
}

static void power_set(const char *prop, unsigned value)
{
    bool locked = bql_locked();
    Error *err = NULL;

    if (!locked) {
        bql_lock();
    }
    if (!object_property_set_uint(power, prop, value, &err)) {
        warn_report_err(err);
    }
    if (!locked) {
        bql_unlock();
    }
}

static bool power_get_bool(const char *prop)
{
    bool locked = bql_locked();
    bool value;

    if (!locked) {
        bql_lock();
    }
    value = object_property_get_bool(power, prop, &error_abort);
    if (!locked) {
        bql_unlock();
    }
    return value;
}

static void power_set_bool(const char *prop, bool value)
{
    bool locked = bql_locked();
    Error *err = NULL;

    if (!locked) {
        bql_lock();
    }
    if (!object_property_set_bool(power, prop, value, &err)) {
        warn_report_err(err);
    }
    if (!locked) {
        bql_unlock();
    }
}

@interface QemuPowerController : NSObject
{
    NSView *view;
    CALayer *dimLayer;
    NSWindow *window;
    NSTextField *fields[NROWS];
    NSStepper *steppers[NROWS];
    NSPopUpButton *statusPopup;
    NSButton *chargerBox;
    NSButton *realisticBox;
    NSTextField *mahLabel;
    BOOL syncing;
}
- (id)initWithView:(NSView *)aView;
- (void)openSettings:(id)sender;
- (void)tick:(NSTimer *)timer;
@end

@implementation QemuPowerController

- (id)initWithView:(NSView *)aView
{
    self = [super init];
    if (self) {
        view = aView;
        dimLayer = [[CALayer alloc] init];
        [dimLayer setBackgroundColor:[[NSColor blackColor] CGColor]];
        [dimLayer setOpacity:0];
        [[view layer] addSublayer:dimLayer];
    }
    return self;
}

- (void)applyDim:(unsigned)brightness
{
    if (brightness > 100) {
        brightness = 100;
    }
    [CATransaction begin];
    [CATransaction setDisableActions:YES];
    /* The view can be resized at any time, so follow its bounds */
    [dimLayer setFrame:[[view layer] bounds]];
    [dimLayer setOpacity:(100 - brightness) / 100.0 * MAX_DIM];
    [CATransaction commit];
}

- (void)syncWidgets
{
    unsigned full, now, i;

    if (!window || ![window isVisible]) {
        return;
    }
    syncing = YES;
    for (i = 0; i < NROWS; i++) {
        unsigned value = power_get(rows[i].prop);

        /* Do not overwrite a value the user is typing */
        if (![fields[i] currentEditor]) {
            [fields[i] setIntegerValue:value];
        }
        [steppers[i] setIntegerValue:value];
    }
    [statusPopup selectItemAtIndex:power_get("status")];
    [chargerBox setState:power_get_bool("charger") ?
        NSControlStateValueOn : NSControlStateValueOff];
    [realisticBox setState:power_get_bool("realistic") ?
        NSControlStateValueOn : NSControlStateValueOff];
    syncing = NO;

    full = (uint64_t)power_get("design-mah") * power_get("health") / 100;
    now = (uint64_t)full * power_get("percent") / 100;
    [mahLabel setStringValue:
        [NSString stringWithFormat:@"Сейчас %u из %u мА·ч", now, full]];
}

/* Polls the device: the guest and QMP can change values at any time */
- (void)tick:(NSTimer *)timer
{
    [self applyDim:power_get("brightness")];
    [self syncWidgets];
}

- (void)valueChanged:(id)sender
{
    NSInteger i = [sender tag];
    NSInteger value;

    if (syncing || i < 0 || i >= NROWS) {
        return;
    }
    value = [sender integerValue];
    value = MAX(rows[i].min, MIN(rows[i].max, value));
    power_set(rows[i].prop, value);
    [self applyDim:power_get("brightness")];
    /* Show the clamped value even in the field being edited */
    [fields[i] setIntegerValue:value];
    [steppers[i] setIntegerValue:value];
    [self syncWidgets];
}

- (void)statusChanged:(id)sender
{
    if (!syncing) {
        power_set("status", [statusPopup indexOfSelectedItem]);
    }
}

- (void)chargerChanged:(id)sender
{
    if (!syncing) {
        power_set_bool("charger", [sender state] == NSControlStateValueOn);
        [self syncWidgets];
    }
}

- (void)realisticChanged:(id)sender
{
    if (!syncing) {
        power_set_bool("realistic", [sender state] == NSControlStateValueOn);
    }
}

- (void)openSettings:(id)sender
{
    static NSString *const states[] = {
        @"Разряжается", @"Заряжается", @"Заряжен", @"Не заряжается",
    };
    const CGFloat rowH = 34, width = 400;
    CGFloat height = 24 + (NROWS + 3) * rowH + 40;
    NSView *content;
    NSTextField *label;
    unsigned i;

    if (window) {
        [self syncWidgets];
        [NSApp activateIgnoringOtherApps:YES];
        [window makeKeyAndOrderFront:nil];
        return;
    }

    window = [[NSWindow alloc]
        initWithContentRect:NSMakeRect(0, 0, width, height)
                  styleMask:NSWindowStyleMaskTitled |
                            NSWindowStyleMaskClosable
                    backing:NSBackingStoreBuffered
                      defer:NO];
    [window setTitle:@"Настройки устройства"];
    [window setReleasedWhenClosed:NO];
    content = [window contentView];

    for (i = 0; i < NROWS; i++) {
        CGFloat y = height - 24 - (i + 1) * rowH;

        label = [NSTextField labelWithString:rows[i].label];
        [label setFrame:NSMakeRect(16, y, 200, 22)];
        [content addSubview:label];

        fields[i] = [[[NSTextField alloc]
            initWithFrame:NSMakeRect(222, y, 90, 22)] autorelease];
        [fields[i] setTag:i];
        [fields[i] setTarget:self];
        [fields[i] setAction:@selector(valueChanged:)];
        [fields[i] setAlignment:NSTextAlignmentRight];
        [content addSubview:fields[i]];

        steppers[i] = [[[NSStepper alloc]
            initWithFrame:NSMakeRect(318, y, 19, 22)] autorelease];
        [steppers[i] setMinValue:rows[i].min];
        [steppers[i] setMaxValue:rows[i].max];
        [steppers[i] setIncrement:rows[i].step];
        [steppers[i] setValueWraps:NO];
        [steppers[i] setTag:i];
        [steppers[i] setTarget:self];
        [steppers[i] setAction:@selector(valueChanged:)];
        [content addSubview:steppers[i]];
    }

    label = [NSTextField labelWithString:@"Статус"];
    [label setFrame:NSMakeRect(16, height - 24 - (NROWS + 1) * rowH, 200, 22)];
    [content addSubview:label];

    statusPopup = [[[NSPopUpButton alloc]
        initWithFrame:NSMakeRect(222, height - 24 - (NROWS + 1) * rowH,
                                 150, 25)
            pullsDown:NO] autorelease];
    for (i = 0; i < ARRAY_SIZE(states); i++) {
        [statusPopup addItemWithTitle:states[i]];
    }
    [statusPopup setTarget:self];
    [statusPopup setAction:@selector(statusChanged:)];
    [content addSubview:statusPopup];

    chargerBox = [NSButton checkboxWithTitle:@"Зарядка подключена"
                                      target:self
                                      action:@selector(chargerChanged:)];
    [chargerBox setFrame:NSMakeRect(16, height - 24 - (NROWS + 2) * rowH,
                                    width - 32, 22)];
    [content addSubview:chargerBox];

    realisticBox = [NSButton
        checkboxWithTitle:@"Реалистичная батарея (заряд меняется сам)"
                   target:self
                   action:@selector(realisticChanged:)];
    [realisticBox setFrame:NSMakeRect(16, height - 24 - (NROWS + 3) * rowH,
                                      width - 32, 22)];
    [content addSubview:realisticBox];

    mahLabel = [NSTextField labelWithString:@""];
    [mahLabel setFrame:NSMakeRect(16, 12, width - 32, 22)];
    [content addSubview:mahLabel];

    [window center];
    [self syncWidgets];
    [NSApp activateIgnoringOtherApps:YES];
    [window makeKeyAndOrderFront:nil];
}

@end

void cocoa_power_init(void *view)
{
    QemuPowerController *controller;
    NSMenu *mainMenu = [NSApp mainMenu];
    NSMenu *menu;
    NSMenuItem *item, *top;
    NSInteger index;
    NSTimer *timer;

    power = object_resolve_path_type("", "virt-power", NULL);
    if (!power) {
        return; /* machine without the device: no menu */
    }

    controller = [[QemuPowerController alloc] initWithView:(NSView *)view];

    menu = [[[NSMenu alloc] initWithTitle:@"Устройство"] autorelease];
    item = [[[NSMenuItem alloc] initWithTitle:@"Батарея и яркость..."
                                       action:@selector(openSettings:)
                                keyEquivalent:@""] autorelease];
    [item setTarget:controller];
    [menu addItem:item];

    top = [[[NSMenuItem alloc] initWithTitle:@"Устройство"
                                      action:nil
                               keyEquivalent:@""] autorelease];
    [top setSubmenu:menu];
    /* Before the Window and Help menus */
    index = MAX((NSInteger)0, [mainMenu numberOfItems] - 2);
    [mainMenu insertItem:top atIndex:index];

    /*
     * This can run on a thread without a running run loop, so attach the
     * timer to the main one explicitly.
     */
    timer = [NSTimer timerWithTimeInterval:0.2
                                    target:controller
                                  selector:@selector(tick:)
                                  userInfo:nil
                                   repeats:YES];
    [[NSRunLoop mainRunLoop] addTimer:timer forMode:NSRunLoopCommonModes];
}
