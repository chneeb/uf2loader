// USB keyboards and gamepads on the native USB port, as menu keys.
//
// Adapted from galagino_pizero's usb_input.c: gamepads are decoded from their
// HID report descriptor (LUFA-derived parser from msx2pico), except for known
// cheap SNES clones, which don't describe themselves reliably and are decoded
// from fixed byte positions (maps measured for frank-snes). Boot protocol
// keyboards work too. XInput (Xbox style) pads are not supported.

#include <stdbool.h>
#include <string.h>

#include "pico/time.h"
#include "tusb.h"
#include "hidparser.h"

#include "key_event.h"
#include "input_usb.h"
#if USB_INFO
#include "host/hcd.h"
#include <stdio.h>
#include "lcdspi.h"
#endif
#if USB_DEBUG
#include <stdarg.h>
#include <stdio.h>
#include "hardware/structs/usb.h"
#include "hardware/sync.h"
#include "host/hcd.h"
#include "lcdspi.h"
#include "text_directory_ui.h"
#endif

// Menu buttons
#define BTN_UP    0x01
#define BTN_DOWN  0x02
#define BTN_LEFT  0x04
#define BTN_RIGHT 0x08
#define BTN_OK    0x10
#define BTN_BACK  0x20

// Gamepad button usages (1-based, as in the HID report descriptor) on pads
// decoded generically. Layouts differ, so two buttons each select and go back.
#define PAD_OK_FIRST    1
#define PAD_OK_LAST     2
#define PAD_BACK_FIRST  3
#define PAD_BACK_LAST   4
#define PAD_SELECT_A    7
#define PAD_SELECT_B    9
#define PAD_START_A     8
#define PAD_START_B    10

#define REPEAT_DELAY_US (400 * 1000)
#define REPEAT_RATE_US (150 * 1000)

#ifndef USB_DEBUG
#define USB_DEBUG 0
#endif
#ifndef USB_INFO
#define USB_INFO 0
#endif

#define MAX_DEV (CFG_TUH_DEVICE_MAX + 2)  // device addresses start at 1, plus hub
#define MAX_ITF CFG_TUH_HID

static HID_ReportInfo_t *pad_info[MAX_DEV][MAX_ITF];
static uint8_t itf_buttons[MAX_DEV][MAX_ITF];

// Fixed-layout pads
typedef struct
{
  uint8_t byte, mask;
} pad_bit_t;

typedef struct
{
  uint16_t vid, pid;
  bool hat;  // false: axes at dx/dy (0x7f centre), true: hat in low nibble of dx
  uint8_t dx, dy;
  pad_bit_t a, b, start, select;
} pad_map_t;

#define SNES_CLONE_BUTTONS {5, 0x20}, {5, 0x40}, {6, 0x20}, {6, 0x10}

static const pad_map_t pad_maps[] = {
    {0x0079, 0x0006, false, 0, 1, SNES_CLONE_BUTTONS},  // DragonRise "USB Gamepad"
    {0x0079, 0x0011, false, 3, 4, SNES_CLONE_BUTTONS},  // SNES clone
    {0x081f, 0xe401, false, 0, 1, SNES_CLONE_BUTTONS},  // SNES clone
    {0x0810, 0xe501, false, 3, 4, SNES_CLONE_BUTTONS},  // SNES clone variant
    {0x046d, 0xc219, true, 5, 0, SNES_CLONE_BUTTONS},   // Logitech
    {0x11ff, 0x3331, false, 0, 1, {5, 0x80}, {5, 0x40}, {6, 0x20}, {6, 0x10}},
    {0x2563, 0x0575, true, 2, 0, {0, 0x04}, {0, 0x02}, {1, 0x02}, {1, 0x01}},
    {0xfeed, 0x2320, true, 5, 0, {6, 0x01}, {6, 0x02}, {7, 0x08}, {7, 0x04}},
};

static const pad_map_t *itf_map[MAX_DEV][MAX_ITF];

#if USB_DEBUG
// Shown in the status bar: the root port's line state (- = nothing attached,
// L = low speed, F = full speed), attach events and completed transfers seen
// by the host stack, devices and HID interfaces mounted, the last interface's
// protocol (k = keyboard, m = mouse, p = parsed pad, f = fixed map, - =
// ignored) and report count, and the start of its last report
static int dbg_devices, dbg_mounted;
static char dbg_proto = ' ';
static unsigned dbg_reports;
static volatile unsigned dbg_attach, dbg_xfers;
static uint8_t dbg_report[3], dbg_report_len;

static void debug_status(const uint8_t *report, uint16_t len)
{
  static const char speed[4] = {'-', 'L', 'F', '?'};
  char msg[64];

  if (report)
  {
    dbg_report_len = len < sizeof(dbg_report) ? len : sizeof(dbg_report);
    memcpy(dbg_report, report, dbg_report_len);
  }
  int n = snprintf(msg, sizeof(msg), "USB %c a%u x%u d%d h%d %c r%u",
                   speed[(usb_hw->sie_status & USB_SIE_STATUS_SPEED_BITS) >> USB_SIE_STATUS_SPEED_LSB],
                   dbg_attach, dbg_xfers, dbg_devices, dbg_mounted, dbg_proto, dbg_reports);
  for (int i = 0; i < dbg_report_len && n < (int)sizeof(msg) - 3; i++)
    n += snprintf(msg + n, sizeof(msg) - n, " %02x", dbg_report[i]);
  text_directory_ui_set_status(msg);
}

// TinyUSB's log (CFG_TUSB_DEBUG_PRINTF): the last lines, drawn above the status
// bar over the file list. Also called from the USB interrupt, so it only
// collects text; usb_input_get_key() draws it.
#define LOG_LINES 10
#define LOG_COLS (LCD_WIDTH / 8)
#define LOG_LINE_HEIGHT 12
static char log_lines[LOG_LINES][LOG_COLS + 1];
static int log_cur, log_col;
static volatile bool log_dirty;

static void log_putc(char c)
{
  if (c == '\r') return;
  if (c == '\n' || log_col >= LOG_COLS)
  {
    log_cur = (log_cur + 1) % LOG_LINES;
    log_col = 0;
    log_lines[log_cur][0] = 0;
    if (c == '\n') return;
  }
  log_lines[log_cur][log_col++] = c;
  log_lines[log_cur][log_col] = 0;
}

int usb_debug_printf(const char *fmt, ...)
{
  char buf[96];
  va_list ap;

  va_start(ap, fmt);
  int n = vsnprintf(buf, sizeof(buf), fmt, ap);
  va_end(ap);

  uint32_t irq = save_and_disable_interrupts();
  for (const char *c = buf; *c; c++) log_putc(*c);
  log_dirty = true;
  restore_interrupts(irq);
  return n;
}

static void log_draw(void)
{
  int y = UI_Y + UI_HEIGHT - 16 - LOG_LINES * LOG_LINE_HEIGHT;

  log_dirty = false;
  draw_rect_spi(0, y, LCD_WIDTH - 1, y + LOG_LINES * LOG_LINE_HEIGHT - 1, BLACK);
  for (int i = 1; i <= LOG_LINES; i++)
  {
    lcd_set_cursor(0, y);
    lcd_print_string_color(log_lines[(log_cur + i) % LOG_LINES], GREEN, BLACK);
    y += LOG_LINE_HEIGHT;
  }
}

// PICO_PANIC_FUNCTION: show the message instead of printing it to the UART
void __attribute__((noreturn)) usb_debug_panic(const char *fmt, ...)
{
  char buf[96];
  va_list ap;

  va_start(ap, fmt);
  vsnprintf(buf, sizeof(buf), fmt, ap);
  va_end(ap);

  for (const char *c = "\nPANIC: "; *c; c++) log_putc(*c);
  for (const char *c = buf; *c; c++) log_putc(*c);
  log_draw();
  while (true) tight_loop_contents();
}

// A crash shows the log instead of hanging silently
void isr_hardfault(void)
{
  for (const char *c = "\nHARD FAULT"; *c; c++) log_putc(*c);
  log_draw();
  while (true) tight_loop_contents();
}

// Called from the USB interrupt for each event queued for tuh_task()
void tuh_event_hook_cb(uint8_t rhport, uint32_t eventid, bool in_isr)
{
  (void)rhport;
  (void)in_isr;
  if (eventid == HCD_EVENT_DEVICE_ATTACH) dbg_attach++;
  else if (eventid == HCD_EVENT_XFER_COMPLETE) dbg_xfers++;
}

static void debug_device_mounted(void)
{
  dbg_devices++;
  debug_status(NULL, 0);
}

void tuh_umount_cb(uint8_t dev_addr)
{
  (void)dev_addr;
  if (dbg_devices) dbg_devices--;
  debug_status(NULL, 0);
}
#endif

// True if one of the interface's top level collections is a gamepad or
// joystick. Only those go through the generic parser: keyboards and wireless
// receivers often have extra interfaces (media keys, NKRO, vendor). TinyUSB's
// tuh_hid_parse_report_descriptor() isn't used: it takes items with a 4 byte
// value as 3 bytes, after which its length count can wrap and it reads far
// past the descriptor.
static bool is_gamepad(uint8_t const *desc, uint16_t len)
{
  uint32_t usage_page = 0;
  int depth = 0;

  for (uint16_t i = 0; i < len;)
  {
    uint8_t item = desc[i++];
    uint16_t size = (item & 3) == 3 ? 4 : (item & 3);

    if (item == 0xFE)  // long item: data size, tag, data
    {
      if (i >= len) break;
      size = 2 + desc[i];
    }
    if (size > len - i) break;

    uint32_t value = 0;
    for (int k = 0; k < size && k < 4; k++) value |= (uint32_t)desc[i + k] << (8 * k);

    switch (item & 0xFC)
    {
      case 0x04:  // Usage Page
        usage_page = value;
        break;
      case 0x08:  // Usage, with its own page if 4 bytes long
        if (depth == 0)
        {
          uint32_t page = size == 4 ? value >> 16 : usage_page;
          uint32_t usage = size == 4 ? value & 0xFFFF : value;
          if (page == HID_USAGE_PAGE_DESKTOP &&
              (usage == HID_USAGE_DESKTOP_GAMEPAD || usage == HID_USAGE_DESKTOP_JOYSTICK))
            return true;
        }
        break;
      case 0xA0:  // Collection
        depth++;
        break;
      case 0xC0:  // End Collection
        if (depth) depth--;
        break;
    }
    i += size;
  }
  return false;
}

// hat switch: 0 = N, clockwise to 7 = NW, anything else = released
static const uint8_t hat_dirs[8] = {
    BTN_UP,   BTN_UP | BTN_RIGHT,   BTN_RIGHT, BTN_DOWN | BTN_RIGHT,
    BTN_DOWN, BTN_DOWN | BTN_LEFT, BTN_LEFT,  BTN_UP | BTN_LEFT};

/* ------------------------------- gamepads ------------------------------- */

// Called by the parser: keep only what a gamepad needs
bool CALLBACK_HIDParser_FilterHIDReportItem(HID_ReportItem_t *const item)
{
  if (item->ItemType != HID_REPORT_ITEM_In) return false;

  switch (item->Attributes.Usage.Page)
  {
    case HID_USAGE_PAGE_DESKTOP:
      switch (item->Attributes.Usage.Usage)
      {
        case HID_USAGE_DESKTOP_X:
        case HID_USAGE_DESKTOP_Y:
        case HID_USAGE_DESKTOP_HAT_SWITCH:
        case HID_USAGE_DESKTOP_DPAD_UP:
        case HID_USAGE_DESKTOP_DPAD_DOWN:
        case HID_USAGE_DESKTOP_DPAD_LEFT:
        case HID_USAGE_DESKTOP_DPAD_RIGHT:
          return true;
      }
      return false;
    case HID_USAGE_PAGE_BUTTON:
      return true;
  }
  return false;
}

// Item value as a signed number if its logical range is signed
static int32_t item_value(const HID_ReportItem_t *item)
{
  int32_t v = item->Value;
  int32_t min = (int32_t)item->Attributes.Logical.Minimum;
  int bits = item->Attributes.BitSize;

  if (min < 0 && bits > 0 && bits < 32 && (v & (1 << (bits - 1)))) v -= 1 << bits;
  return v;
}

// -1, 0 or 1 for an axis, with a dead zone of a quarter of each half
static int axis_dir(const HID_ReportItem_t *item)
{
  int32_t min = (int32_t)item->Attributes.Logical.Minimum;
  int32_t max = (int32_t)item->Attributes.Logical.Maximum;
  if (max <= min) return 0;

  int32_t center = min + (max - min) / 2;
  int32_t dead = (max - min) / 8;
  int32_t v = item_value(item);
  if (v < center - dead) return -1;
  if (v > center + dead) return 1;
  return 0;
}

static uint8_t parse_gamepad(HID_ReportInfo_t *info, const uint8_t *report)
{
  uint8_t b = 0;

  for (HID_ReportItem_t *item = info->FirstReportItem; item; item = item->Next)
  {
    // skip items belonging to another report id
    const uint8_t *data = report;
    if (item->ReportID)
    {
      if (item->ReportID != report[0]) continue;
      data++;
    }
    if (!USB_GetHIDReportItemInfo(item->ReportID, data, item)) continue;

    if (item->Attributes.Usage.Page == HID_USAGE_PAGE_DESKTOP)
    {
      switch (item->Attributes.Usage.Usage)
      {
        case HID_USAGE_DESKTOP_X: {
          int d = axis_dir(item);
          if (d < 0) b |= BTN_LEFT;
          if (d > 0) b |= BTN_RIGHT;
          break;
        }
        case HID_USAGE_DESKTOP_Y: {
          int d = axis_dir(item);
          if (d < 0) b |= BTN_UP;
          if (d > 0) b |= BTN_DOWN;
          break;
        }
        case HID_USAGE_DESKTOP_HAT_SWITCH: {
          uint32_t h = item->Value - item->Attributes.Logical.Minimum;
          if (h < 8) b |= hat_dirs[h];
          break;
        }
        case HID_USAGE_DESKTOP_DPAD_UP:
          if (item->Value) b |= BTN_UP;
          break;
        case HID_USAGE_DESKTOP_DPAD_DOWN:
          if (item->Value) b |= BTN_DOWN;
          break;
        case HID_USAGE_DESKTOP_DPAD_LEFT:
          if (item->Value) b |= BTN_LEFT;
          break;
        case HID_USAGE_DESKTOP_DPAD_RIGHT:
          if (item->Value) b |= BTN_RIGHT;
          break;
      }
    }
    else if (item->Attributes.Usage.Page == HID_USAGE_PAGE_BUTTON && item->Value)
    {
      int u = item->Attributes.Usage.Usage;
      if ((u >= PAD_OK_FIRST && u <= PAD_OK_LAST) || u == PAD_START_A || u == PAD_START_B)
        b |= BTN_OK;
      if ((u >= PAD_BACK_FIRST && u <= PAD_BACK_LAST) || u == PAD_SELECT_A || u == PAD_SELECT_B)
        b |= BTN_BACK;
    }
  }
  return b;
}

static inline bool pad_bit(const uint8_t *r, uint16_t len, pad_bit_t b)
{
  return b.byte < len && (r[b.byte] & b.mask);
}

static uint8_t parse_mapped(const pad_map_t *m, const uint8_t *r, uint16_t len)
{
  uint8_t b = 0;

  if (!m->hat)
  {
    if (m->dx < len && r[m->dx] < 0x40) b |= BTN_LEFT;
    if (m->dx < len && r[m->dx] > 0xc0) b |= BTN_RIGHT;
    if (m->dy < len && r[m->dy] < 0x40) b |= BTN_UP;
    if (m->dy < len && r[m->dy] > 0xc0) b |= BTN_DOWN;
  }
  else if (m->dx < len)
  {
    uint8_t h = r[m->dx] & 0x0f;
    if (h < 8) b |= hat_dirs[h];
  }

  if (pad_bit(r, len, m->a) || pad_bit(r, len, m->start)) b |= BTN_OK;
  if (pad_bit(r, len, m->b) || pad_bit(r, len, m->select)) b |= BTN_BACK;
  return b;
}

/* ------------------------------- keyboards ------------------------------ */

static uint8_t parse_keyboard(const hid_keyboard_report_t *r)
{
  uint8_t b = 0;

  for (int i = 0; i < 6; i++)
  {
    // The number pad's 8/2/4/6 are arrows too, NumLock on or off: a keyboard
    // sends the same key codes either way, NumLock is only the host's reading
    // of them (and its LED), so standalone number pads work as well
    switch (r->keycode[i])
    {
      case HID_KEY_ARROW_UP:
      case HID_KEY_KEYPAD_8:
        b |= BTN_UP;
        break;
      case HID_KEY_ARROW_DOWN:
      case HID_KEY_KEYPAD_2:
        b |= BTN_DOWN;
        break;
      case HID_KEY_ARROW_LEFT:
      case HID_KEY_KEYPAD_4:
        b |= BTN_LEFT;
        break;
      case HID_KEY_ARROW_RIGHT:
      case HID_KEY_KEYPAD_6:
        b |= BTN_RIGHT;
        break;
      case HID_KEY_ENTER:
      case HID_KEY_KEYPAD_ENTER:
        b |= BTN_OK;
        break;
      case HID_KEY_BACKSPACE:
      case HID_KEY_ESCAPE:
        b |= BTN_BACK;
        break;
    }
  }
  return b;
}

/* --------------------------- TinyUSB callbacks -------------------------- */

#if USB_INFO
// Test build (UF2LOADER_USB_INFO): one line per HID interface above the status
// bar, redrawn from the main loop only (no TinyUSB log, nothing drawn in the
// callbacks, so the set-up keeps the normal build's timing): device and
// interface, its declared protocol (k keyboard, m mouse, - other), the
// protocol mode TinyUSB has (B boot, R report), reports received, the last
// report's length and first bytes. Every interface is read.
static char info_proto[MAX_DEV][MAX_ITF];
static uint32_t info_count[MAX_DEV][MAX_ITF];
static uint8_t info_len[MAX_DEV][MAX_ITF], info_bytes[MAX_DEV][MAX_ITF][8];
static volatile bool info_dirty;
// First line: devices attached (root port and hub events), USB transfers
// completed, devices fully set up (tuh_mount_cb) now connected, and the last
// set-up device's address, VID:PID and HID interfaces in use of CFG_TUH_HID
static volatile uint32_t info_attach, info_xfers;
static int info_devices;
static uint8_t info_last_dev;
static uint16_t info_last_vid, info_last_pid;

void tuh_event_hook_cb(uint8_t rhport, uint32_t eventid, bool in_isr)
{
  (void)rhport;
  (void)in_isr;
  if (eventid == HCD_EVENT_DEVICE_ATTACH) info_attach++;
  else if (eventid == HCD_EVENT_XFER_COMPLETE) info_xfers++;
}

void tuh_umount_cb(uint8_t dev_addr)
{
  (void)dev_addr;
  if (info_devices) info_devices--;
  info_dirty = true;
}

static void info_draw(void);
static char info_panic_msg[48];

// PICO_PANIC_FUNCTION in the info build: the message in red on the info lines
// (TinyUSB's host driver panics on a data sequence error), then stop
void __attribute__((noreturn)) usb_info_panic(const char *fmt, ...)
{
  va_list ap;
  va_start(ap, fmt);
  vsnprintf(info_panic_msg, sizeof(info_panic_msg), fmt, ap);
  va_end(ap);
  info_draw();
  while (true) tight_loop_contents();
}

void isr_hardfault(void)
{
  snprintf(info_panic_msg, sizeof(info_panic_msg), "HARD FAULT");
  info_draw();
  while (true) tight_loop_contents();
}

static void info_draw(void)
{
  int y = UI_Y + UI_HEIGHT - 16 - 6 * 12;
  draw_rect_spi(0, y, LCD_WIDTH - 1, y + 6 * 12 - 1, BLACK);
  info_dirty = false;
  {
    int used = 0;
    for (int d = 0; d < MAX_DEV; d++)
      for (int i = 0; i < MAX_ITF; i++) used += info_proto[d][i] != 0;
    char line[48];
    snprintf(line, sizeof(line), "t%lu att%lu xf%lu dev%d d%u %04x:%04x hid%d/%d",
             (unsigned long)(time_us_32() / 1000000), (unsigned long)info_attach,
             (unsigned long)info_xfers, info_devices, info_last_dev, info_last_vid, info_last_pid,
             used, MAX_ITF);
    lcd_set_cursor(0, y);
    lcd_print_string_color(line, CYAN, BLACK);
    y += 12;
  }
  if (info_panic_msg[0])
  {
    lcd_set_cursor(0, y);
    lcd_print_string_color("PANIC:", WHITE, RED);
    lcd_print_string_color(info_panic_msg, WHITE, RED);
    return;
  }
  for (int d = 0; d < MAX_DEV; d++)
  {
    for (int i = 0; i < MAX_ITF; i++)
    {
      if (!info_proto[d][i]) continue;
      char line[48];
      int n = snprintf(line, sizeof(line), "d%d i%d %c %c n%lu L%u", d, i, info_proto[d][i],
                       tuh_hid_get_protocol(d, i) == HID_PROTOCOL_BOOT ? 'B' : 'R',
                       (unsigned long)info_count[d][i], info_len[d][i]);
      for (int k = 0; k < info_len[d][i] && k < 8 && n < (int)sizeof(line) - 3; k++)
        n += snprintf(line + n, sizeof(line) - n, " %02x", info_bytes[d][i][k]);
      lcd_set_cursor(0, y);
      lcd_print_string_color(line, YELLOW, BLACK);
      y += 12;
      if (y > UI_Y + UI_HEIGHT - 16 - 12) return;
    }
  }
}
#endif

// Keyboard interfaces, asked for the boot protocol again once their device is
// mounted (tuh_mount_cb)
static bool itf_keyboard[MAX_DEV][MAX_ITF];

// The whole device is configured: ask its keyboards for the boot protocol
// (8-byte reports) once more. TinyUSB asks while configuring each interface
// but ignores a refusal, and the user's wireless keyboard receiver (Olimex)
// was not read in the menu except in the slower USB debug build. Here no
// other interface waits for the control pipe.
void tuh_mount_cb(uint8_t dev_addr)
{
#if USB_INFO
  info_devices++;
  info_last_dev = dev_addr;
  tuh_vid_pid_get(dev_addr, &info_last_vid, &info_last_pid);
  info_dirty = true;
#endif
  if (dev_addr < MAX_DEV)
  {
    for (uint8_t i = 0; i < MAX_ITF; i++)
    {
      if (itf_keyboard[dev_addr][i]) tuh_hid_set_protocol(dev_addr, i, HID_PROTOCOL_BOOT);
    }
  }
#if USB_DEBUG
  debug_device_mounted();
#endif
}

void tuh_hid_mount_cb(uint8_t dev_addr, uint8_t instance, uint8_t const *desc_report,
                      uint16_t desc_len)
{
  uint8_t proto = tuh_hid_interface_protocol(dev_addr, instance);
  uint16_t vid = 0, pid = 0;

  tuh_vid_pid_get(dev_addr, &vid, &pid);

  if (dev_addr < MAX_DEV && instance < MAX_ITF)
  {
    itf_buttons[dev_addr][instance] = 0;
    itf_keyboard[dev_addr][instance] = proto == HID_ITF_PROTOCOL_KEYBOARD;
#if USB_INFO
    info_proto[dev_addr][instance] = proto == HID_ITF_PROTOCOL_KEYBOARD ? 'k' : proto == HID_ITF_PROTOCOL_MOUSE ? 'm' : '-';
    info_count[dev_addr][instance] = 0;
    info_len[dev_addr][instance] = 0;
    info_dirty = true;
#endif
    itf_map[dev_addr][instance] = NULL;
    for (unsigned i = 0; i < count_of(pad_maps); i++)
    {
      if (pad_maps[i].vid == vid && pad_maps[i].pid == pid) itf_map[dev_addr][instance] = &pad_maps[i];
    }

    // Keyboards are already in boot protocol: TinyUSB sets it while
    // configuring the interface. Setting it again here would take the control
    // pipe that the next interface of a composite device (a keyboard and
    // mouse receiver) needs for its own configuration.
    if (proto == HID_ITF_PROTOCOL_NONE && !itf_map[dev_addr][instance] &&
             is_gamepad(desc_report, desc_len))
    {
      if (pad_info[dev_addr][instance]) USB_FreeReportInfo(pad_info[dev_addr][instance]);
      pad_info[dev_addr][instance] = NULL;
      if (USB_ProcessHIDReport(desc_report, desc_len, &pad_info[dev_addr][instance]) !=
          HID_PARSE_Successful)
      {
        if (pad_info[dev_addr][instance]) USB_FreeReportInfo(pad_info[dev_addr][instance]);
        pad_info[dev_addr][instance] = NULL;
      }
    }

#if USB_DEBUG
    dbg_proto = proto == HID_ITF_PROTOCOL_KEYBOARD ? 'k'
                : proto == HID_ITF_PROTOCOL_MOUSE  ? 'm'
                : itf_map[dev_addr][instance]      ? 'f'
                : pad_info[dev_addr][instance]     ? 'p'
                                                   : '-';
#endif
  }

#if USB_DEBUG
  dbg_mounted++;
  debug_status(NULL, 0);
#endif

  // Only interfaces the menu reads get report transfers, as PicoGameDos does
  // (its keyboard code works with a wireless keyboard receiver that the menu
  // did not read on the Olimex): a receiver's other interfaces (mouse, media
  // keys, vendor) are left alone. Unknown devices are still read in the USB
  // debug build, which shows their reports.
  bool used = proto == HID_ITF_PROTOCOL_KEYBOARD;
  if (dev_addr < MAX_DEV && instance < MAX_ITF)
  {
    used = used || itf_map[dev_addr][instance] || pad_info[dev_addr][instance];
  }
  if (used || USB_DEBUG || USB_INFO)
  {
    tuh_hid_receive_report(dev_addr, instance);
  }

}

void tuh_hid_umount_cb(uint8_t dev_addr, uint8_t instance)
{
#if USB_DEBUG
  if (dbg_mounted) dbg_mounted--;
  debug_status(NULL, 0);
#endif
  if (dev_addr < MAX_DEV && instance < MAX_ITF)
  {
    itf_buttons[dev_addr][instance] = 0;
    itf_keyboard[dev_addr][instance] = false;
#if USB_INFO
    info_proto[dev_addr][instance] = 0;
    info_dirty = true;
#endif
    if (pad_info[dev_addr][instance]) USB_FreeReportInfo(pad_info[dev_addr][instance]);
    pad_info[dev_addr][instance] = NULL;
  }
}

void tuh_hid_report_received_cb(uint8_t dev_addr, uint8_t instance, uint8_t const *report,
                                uint16_t len)
{
#if USB_INFO
  if (dev_addr < MAX_DEV && instance < MAX_ITF)
  {
    info_count[dev_addr][instance]++;
    info_len[dev_addr][instance] = (uint8_t)(len > 255 ? 255 : len);
    memcpy(info_bytes[dev_addr][instance], report, len < 8 ? len : 8);
    info_dirty = true;
  }
#endif

  if (dev_addr < MAX_DEV && instance < MAX_ITF)
  {
    uint8_t proto = tuh_hid_interface_protocol(dev_addr, instance);
    const pad_map_t *map = itf_map[dev_addr][instance];

    if (proto == HID_ITF_PROTOCOL_KEYBOARD && len >= sizeof(hid_keyboard_report_t))
      // 9 bytes: a report-protocol report, its report ID first (the boot
      // protocol request was refused), the boot layout after it
      itf_buttons[dev_addr][instance] =
          parse_keyboard((const hid_keyboard_report_t *)(len == 9 ? report + 1 : report));
    else if (map)
      itf_buttons[dev_addr][instance] = parse_mapped(map, report, len);
    else if (pad_info[dev_addr][instance])
      itf_buttons[dev_addr][instance] = parse_gamepad(pad_info[dev_addr][instance], report);
  }

#if USB_DEBUG
  dbg_reports++;
  debug_status(report, len);
#endif

  tuh_hid_receive_report(dev_addr, instance);
}

/* ------------------------------ menu keys ------------------------------- */

static uint8_t last_buttons;
static uint8_t repeat_button;
static uint32_t repeat_time;

void usb_input_init(void)
{
  tuh_init(BOARD_TUH_RHPORT);
}

int usb_input_get_key(void)
{
  uint32_t now = time_us_32();
  uint8_t buttons = 0;

  // TinyUSB's host steps run from tuh_task(), at most every 10 ms, as in the
  // DVI apps (PicoGameDos, pico-scumm: once a frame). Called in the menu's
  // tight loop, each control transfer's next stage went out at once, and the
  // user's Logitech keyboard receiver (Olimex) stopped answering inside its
  // first interface's set-up (the RP2040/RP2350 host driver ignores a device
  // that times out, so the set-up hangs). The USB debug build, slower through
  // its log, and the apps read it.
  static uint32_t task_time;
  if ((int32_t)(now - task_time) >= 0)
  {
    task_time = now + 10 * 1000;
    tuh_task();
  }

#if USB_INFO
  static uint32_t info_time;
  if ((int32_t)(now - info_time) >= 0)
  {
    info_time = now + 250 * 1000;
    info_draw();
  }
#endif

#if USB_DEBUG
  // Refresh a few times a second, so the line state and counters stay current
  // even when enumeration stops before any callback
  static uint32_t debug_time;
  if ((int32_t)(now - debug_time) >= 0)
  {
    debug_time = now + 250 * 1000;
    debug_status(NULL, 0);
  }
  if (log_dirty) log_draw();
#endif

  for (int d = 0; d < MAX_DEV; d++)
  {
    for (int i = 0; i < MAX_ITF; i++) buttons |= itf_buttons[d][i];
  }

  uint8_t pressed = buttons & ~last_buttons;
  last_buttons = buttons;

  if (!(buttons & repeat_button)) repeat_button = 0;

  if (pressed & (BTN_UP | BTN_DOWN))
  {
    repeat_button = (pressed & BTN_UP) ? BTN_UP : BTN_DOWN;
    repeat_time = now + REPEAT_DELAY_US;
    return repeat_button == BTN_UP ? KEY_ARROW_UP : KEY_ARROW_DOWN;
  }
  if (pressed & BTN_OK) return KEY_ENTER;
  if (pressed & (BTN_BACK | BTN_LEFT)) return KEY_BACKSPACE;

  if (repeat_button && (int32_t)(now - repeat_time) >= 0)
  {
    repeat_time = now + REPEAT_RATE_US;
    return repeat_button == BTN_UP ? KEY_ARROW_UP : KEY_ARROW_DOWN;
  }

  return -1;
}
