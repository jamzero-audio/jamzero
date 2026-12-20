// LVGL 9 configuration: software rendering, no OS, static memory pool, only what the touchscreen UI needs.
// Anything not defined here keeps the default of lv_conf_internal.h.
#ifndef LV_CONF_H
#define LV_CONF_H

// Memory: LVGL's own allocator on a static pool (no heap, same behavior on host and ESP32-P4)
#define LV_USE_STDLIB_MALLOC LV_STDLIB_BUILTIN
#define LV_USE_STDLIB_STRING LV_STDLIB_BUILTIN
#define LV_USE_STDLIB_SPRINTF LV_STDLIB_BUILTIN
// A 60-preset package with an effects list peaked at 164 KiB and halted LVGL at 192 KiB; a computer build gives more, since
// every plugin editor open in a host shares this pool
#ifdef JAMZERO_LVGL_POOL_BYTES
#define LV_MEM_SIZE JAMZERO_LVGL_POOL_BYTES
#else
#define LV_MEM_SIZE (512 * 1024)
#endif

// On the ESP32-P4 the pool lives in PSRAM (internal RAM is scarce there): the platform provides the allocation
#ifdef ESP_PLATFORM
#ifdef __cplusplus
extern "C" void* jamzero_lvgl_pool_alloc(unsigned long bytes);
#else
void* jamzero_lvgl_pool_alloc(unsigned long bytes);
#endif
#define LV_MEM_POOL_ALLOC(size) jamzero_lvgl_pool_alloc(size)
#endif
// The UI task is the only LVGL caller
#define LV_USE_OS LV_OS_NONE

// 32-bit framebuffer; the desktop window and the screenshot tests use the same format
#define LV_COLOR_FORMAT_DEFAULT LV_COLOR_FORMAT_XRGB8888

// Software renderer only, no assembly or vendor GPU back ends
#define LV_USE_DRAW_SW 1
#define LV_USE_DRAW_SW_ASM LV_DRAW_SW_ASM_NONE
#define LV_DRAW_SW_COMPLEX 1

// A failed assert (e.g. an exhausted memory pool) stops the process with a message instead of the default endless loop
#include <stdio.h>
#include <stdlib.h>
#define LV_ASSERT_HANDLER do { fputs("LVGL assert failed (memory pool exhausted?)\n", stderr); abort(); } while(0);

// Diagnostics: asserts on, log off (errors would go through the UI task)
#define LV_USE_LOG 0
#define LV_USE_ASSERT_NULL 1
#define LV_USE_ASSERT_MALLOC 1
#define LV_USE_ASSERT_STYLE 0
#define LV_USE_ASSERT_MEM_INTEGRITY 0
#define LV_USE_ASSERT_OBJ 0

// Fonts used by the screens (the vendored copy only contains these)
#define LV_FONT_MONTSERRAT_12 1
#define LV_FONT_MONTSERRAT_14 1
#define LV_FONT_MONTSERRAT_16 1
#define LV_FONT_MONTSERRAT_20 1
#define LV_FONT_MONTSERRAT_28 1
#define LV_FONT_MONTSERRAT_40 1
// A computer's window draws the same letters from their outlines, at the density of its display (third_party/fonts)
#ifdef JAMZERO_SCALABLE_FONTS
#define LV_USE_TINY_TTF 1
#endif
#define LV_FONT_DEFAULT &lv_font_montserrat_16

// Widgets: the screens only use these
#define LV_USE_ARC 0
#define LV_USE_BAR 1
#define LV_USE_BUTTON 1
#define LV_USE_BUTTONMATRIX 1
#define LV_USE_CALENDAR 0
#define LV_USE_CANVAS 0
#define LV_USE_CHART 0
#define LV_USE_CHECKBOX 0
#define LV_USE_DROPDOWN 0
#define LV_USE_IMAGE 1
#define LV_USE_IMAGEBUTTON 0
#define LV_USE_KEYBOARD 1
#define LV_USE_LABEL 1
#define LV_USE_LED 0
#define LV_USE_LINE 0
#define LV_USE_LIST 0
#define LV_USE_MENU 0
#define LV_USE_MSGBOX 0
#define LV_USE_ROLLER 0
#define LV_USE_SCALE 0
#define LV_USE_SLIDER 1
#define LV_USE_SPAN 0
#define LV_USE_SPINBOX 0
#define LV_USE_SPINNER 0
#define LV_USE_SWITCH 1
#define LV_USE_TABLE 0
#define LV_USE_TABVIEW 0
#define LV_USE_TEXTAREA 1
#define LV_USE_TILEVIEW 0
#define LV_USE_WIN 0

// Layouts used to place rows and columns
#define LV_USE_FLEX 1
#define LV_USE_GRID 0

// The screens apply their own dark palette on top of the default theme
#define LV_USE_THEME_DEFAULT 1
#define LV_THEME_DEFAULT_DARK 1
#define LV_THEME_DEFAULT_GROW 0
#define LV_THEME_DEFAULT_TRANSITION_TIME 0

// Not needed on a small touch screen
#define LV_USE_SNAPSHOT 0
#define LV_USE_SYSMON 0
#define LV_USE_PROFILER 0
#define LV_BUILD_EXAMPLES 0
#define LV_USE_DEMO_WIDGETS 0

#endif
