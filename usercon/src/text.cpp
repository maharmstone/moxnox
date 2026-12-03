// SPDX-License-Identifier: GPL-2.0-only
module;

#include <stdint.h>
#include <span>
#include <string_view>
#include <string.h>
#include <stdlib.h>

export module text;

import nt;
import cp437;
import vt100;
import print;
import moxnox_ioctls;

using namespace std;

export span<uint16_t> text_console;

enum class console_colour : uint8_t {
    black = 0,
    blue = 1,
    green = 2,
    cyan = 3,
    red = 4,
    magenta = 5,
    brown = 6,
    light_grey = 7,
    dark_grey = 8,
    light_blue = 9,
    light_green = 10,
    light_cyan = 11,
    light_red = 12,
    light_magenta = 13,
    yellow = 14,
    white = 15
};

static const enum console_colour vt100_colours_text[] = {
    console_colour::black,
    console_colour::red,
    console_colour::green,
    console_colour::brown,
    console_colour::blue,
    console_colour::magenta,
    console_colour::cyan,
    console_colour::light_grey,
};

static const enum console_colour vt100_bright_colours_text[] = {
    console_colour::dark_grey,
    console_colour::light_red,
    console_colour::light_green,
    console_colour::yellow,
    console_colour::light_blue,
    console_colour::light_magenta,
    console_colour::light_cyan,
    console_colour::white,
};

struct console_text {
    void console_overflow(unsigned int rows = 1);
    static void handle_sgr_part_num(unsigned int num);
    void print_chars(span<const char32_t> s);
    void cursor_changed() { }
    void scroll_down(unsigned int rows);
    void enable_cursor(bool enable);
    void move_cursor();
    void erase_in_line(unsigned int param) const;
    void erase_in_display(unsigned int param) const;
    void delete_chars(unsigned int num);
    void erase_chars(unsigned int num);
    void insert_chars(unsigned int num);
    void insert_lines(unsigned int num);
    void delete_lines(unsigned int num);
    void enter_alt_screen();
    void exit_alt_screen();
    void write_input_data(string_view);
    static uint32_t get_bg_colour() { return 0x000000; }

    // FIXME - would need atexit
    // ~console_text() {
    //     if (section != 0)
    //         NtClose(section);
    //
    //     if (normal_text_backup)
    //         free(normal_text_backup);
    //
    //     free(tab_stops);
    // }

    unsigned int cursor_x = 0, cursor_y = 0;
    unsigned int console_rows, console_cols;
    unsigned int scroll_top = 0, scroll_bottom;
    unsigned int normal_cursor_x = 0, normal_cursor_y = 0;
    unsigned int normal_scroll_top = 0, normal_scroll_bottom = 0;
    uint16_t* normal_text_backup = nullptr;
    bool* tab_stops;
    unsigned int tab_stops_count;

    bool decckm = false;
    bool auto_wrap = true;
    bool insert_mode = false;
    bool cursor_enabled = true;
    HANDLE section = 0;
    HANDLE server_handle = 0;
};

static_assert(vt100_console_with_tab_stops<console_text>);

export console_text console_text_inst;

static const unsigned int DEFAULT_BG_COLOUR_INDEX = 0;
static const unsigned int DEFAULT_FG_COLOUR_INDEX = 7;
static uint32_t bg_colour_index = 0, fg_colour_index = 7;
static const auto DEFAULT_BG_COLOUR_TEXT = console_colour::black;
static const auto DEFAULT_FG_COLOUR_TEXT = console_colour::light_grey;
static enum console_colour bg_colour_text = DEFAULT_BG_COLOUR_TEXT;
static enum console_colour fg_colour_text = DEFAULT_FG_COLOUR_TEXT;
static bool bg_bright = false, fg_bright = false, bold = false;
static bool reverse_video = false;

export void flush_text_console() {
    void* flush_addr = text_console.data();
    size_t flush_size = text_console.size_bytes();
    IO_STATUS_BLOCK iosb;

    auto status = NtFlushVirtualMemory(NtCurrentProcess(), &flush_addr,
                                       &flush_size, &iosb);
    if (!success(status)) {
        print("NtFlushVirtualMemory returned {}\n", status);
        return;
    }
}

static constexpr uint16_t text_console_val(uint8_t c, enum console_colour bg,
                                           enum console_colour fg) {
    return (uint16_t)(((uint16_t)bg << 12) | ((uint16_t)fg << 8) | c);
}

static void text_console_putc(uint8_t x, uint8_t y, char32_t cp,
                              enum console_colour bg, enum console_colour fg) {
    auto c = cp437(cp);

    if (reverse_video)
        swap(bg, fg);

    text_console[(y * console_text_inst.console_cols) + x] = text_console_val((uint8_t)c, bg, fg);
}

void console_text::console_overflow(unsigned int rows) {
    auto region_size = scroll_bottom - scroll_top + 1;

    if (rows >= region_size) {
        for (unsigned int y = scroll_top; y <= scroll_bottom; y++) {
            for (unsigned int x = 0; x < console_cols; x++) {
                text_console_putc((uint8_t)x, (uint8_t)y, ' ',
                                  bg_colour_text, fg_colour_text);
            }
        }

        return;
    }

    memmove(&text_console[scroll_top * console_cols],
            &text_console[(scroll_top + rows) * console_cols],
            (region_size - rows) * console_cols * sizeof(uint16_t));

    for (unsigned int y = scroll_bottom - rows + 1; y <= scroll_bottom; y++) {
        for (unsigned int x = 0; x < console_cols; x++) {
            text_console_putc((uint8_t)x, (uint8_t)y, ' ',
                              bg_colour_text, fg_colour_text);
        }
    }
}

static void recalc_colours_text(bool fg) {
    bool bright = fg ? fg_bright : bg_bright;
    unsigned int index = fg ? fg_colour_index : bg_colour_index;
    enum console_colour* colour = fg ? &fg_colour_text : &bg_colour_text;

    if (bright || (fg && bold))
        *colour = vt100_bright_colours_text[index];
    else
        *colour = vt100_colours_text[index];
}

void console_text::handle_sgr_part_num(unsigned int num) {
    switch (num) {
        case 0: // reset
            fg_colour_index = DEFAULT_FG_COLOUR_INDEX;
            fg_bright = false;
            fg_colour_text = DEFAULT_FG_COLOUR_TEXT;

            bg_colour_index = DEFAULT_BG_COLOUR_INDEX;
            bg_bright = false;
            bg_colour_text = DEFAULT_BG_COLOUR_TEXT;

            bold = false;
            reverse_video = false;
            break;

        case 1:
            bold = true;
            recalc_colours_text(true);
            break;

        // FIXME - 5 - blink

        case 7:
            reverse_video = true;
            break;

        case 22:
            bold = false;
            recalc_colours_text(false);
            break;

        // FIXME - 25 - not blinking

        case 27:
            reverse_video = false;
            break;

        case 30:
        case 31:
        case 32:
        case 33:
        case 34:
        case 35:
        case 36:
        case 37:
            fg_colour_index = num - 30;
            fg_bright = false;
            recalc_colours_text(true);
            break;

        case 39:
            fg_colour_index = DEFAULT_FG_COLOUR_INDEX;
            fg_bright = false;
            fg_colour_text = DEFAULT_FG_COLOUR_TEXT;
            break;

        case 40:
        case 41:
        case 42:
        case 43:
        case 44:
        case 45:
        case 46:
        case 47:
            bg_colour_index = num - 40;
            bg_bright = false;
            recalc_colours_text(false);
            break;

        case 49:
            bg_colour_index = DEFAULT_BG_COLOUR_INDEX;
            bg_colour_text = DEFAULT_BG_COLOUR_TEXT;
            bg_bright = false;
            break;

        case 90:
        case 91:
        case 92:
        case 93:
        case 94:
        case 95:
        case 96:
        case 97:
            fg_colour_index = num - 90;
            fg_bright = true;
            recalc_colours_text(true);
            break;

        case 100:
        case 101:
        case 102:
        case 103:
        case 104:
        case 105:
        case 106:
        case 107:
            bg_colour_index = num - 100;
            bg_bright = true;
            recalc_colours_text(false);
            break;
    }
}

void console_text::print_chars(span<const char32_t> s) {
    for (auto c : s) {
        if (c == '\r')
            cursor_x = 0;
        else if (c == '\n') {
            cursor_y++;

            if (cursor_y == scroll_bottom + 1) {
                console_overflow();
                cursor_y = scroll_bottom;
            }
        } else if (c == '\b') {
            if (cursor_x > 0)
                cursor_x--;
        } else if (c == '\a') {
            // FIXME - handle bell
        } else {
            if (insert_mode)
                insert_chars(1);

            text_console_putc((uint8_t)cursor_x, (uint8_t)cursor_y, c,
                              bg_colour_text, fg_colour_text);

            cursor_x++;

            if (cursor_x == console_cols) {
                if (auto_wrap) {
                    cursor_x = 0;
                    cursor_y++;

                    if (cursor_y == console_rows) {
                        console_overflow();
                        cursor_y = console_rows - 1;
                    }
                } else
                    cursor_x = console_cols - 1;
            }
        }
    }
}

void console_text::scroll_down(unsigned int rows) {
    auto region_size = scroll_bottom - scroll_top + 1;

    if (rows >= region_size) {
        for (unsigned int y = scroll_top; y <= scroll_bottom; y++) {
            for (unsigned int x = 0; x < console_cols; x++) {
                text_console_putc((uint8_t)x, (uint8_t)y, ' ',
                                  bg_colour_text, fg_colour_text);
            }
        }

        return;
    }

    memmove(&text_console[(scroll_top + rows) * console_cols],
            &text_console[scroll_top * console_cols],
            (region_size - rows) * console_cols * sizeof(uint16_t));

    for (unsigned int y = scroll_top; y < scroll_top + rows; y++) {
        for (unsigned int x = 0; x < console_cols; x++) {
            text_console_putc((uint8_t)x, (uint8_t)y, ' ',
                              bg_colour_text, fg_colour_text);
        }
    }
}

void console_text::enable_cursor(bool enable) {
    cursor_enabled = enable;

    move_cursor();
}

void console_text::move_cursor() {
    IO_STATUS_BLOCK iosb;
    MOXNOX_SET_CURSOR mnsc;

    mnsc.x = cursor_x;
    mnsc.y = cursor_y;
    mnsc.enabled = cursor_enabled;

    auto status = NtDeviceIoControlFile(section, 0, nullptr, nullptr, &iosb,
                                        IOCTL_MOXNOX_CONSOLE_SET_CURSOR, &mnsc,
                                        sizeof(mnsc), nullptr, 0);
    if (!success(status)) {
        print("IOCTL_MOXNOX_CONSOLE_SET_CURSOR returned {}\n", status);
        return;
    }
}

void console_text::erase_in_line(unsigned int param) const {
    switch (param) {
        case 0: { // clear from cursor to end of line
            if (cursor_x == console_cols)
                break;

            for (uint8_t x = (uint8_t)cursor_x; x < console_cols; x++) {
                text_console_putc(x, (uint8_t)cursor_y, ' ', bg_colour_text,
                                  fg_colour_text);
            }

            break;
        }

        case 1: { // clear from beginning of line to cursor
            for (uint8_t x = 0; x <= cursor_x; x++) {
                text_console_putc(x, (uint8_t)cursor_y, ' ', bg_colour_text,
                                  fg_colour_text);
            }

            break;
        }

        case 2: { // clear entire line
            for (uint8_t x = 0; x < console_cols; x++) {
                text_console_putc(x, (uint8_t)cursor_y, ' ', bg_colour_text,
                                  fg_colour_text);
            }

            break;
        }
    }
}

void console_text::erase_in_display(unsigned int param) const {
    switch (param) {
        case 0: // clear from cursor to end of screen
            if (cursor_y == console_rows)
                break;

            for (uint8_t x = (uint8_t)cursor_x; x < console_cols; x++) {
                text_console_putc(x, (uint8_t)cursor_y, ' ', bg_colour_text,
                                  fg_colour_text);
            }

            for (uint8_t y = (uint8_t)(cursor_y + 1); y < console_rows; y++) {
                for (uint8_t x = 0; x < console_cols; x++) {
                    text_console_putc(x, y, ' ', bg_colour_text,
                                      fg_colour_text);
                }
            }

            break;

        case 1: // clear from beginning of screen to cursor
            for (uint8_t y = 0; y < cursor_y; y++) {
                for (uint8_t x = 0; x < console_cols; x++) {
                    text_console_putc(x, y, ' ', bg_colour_text,
                                      fg_colour_text);
                }
            }

            for (uint8_t x = 0; x < cursor_x; x++) {
                text_console_putc(x, (uint8_t)cursor_y, ' ', bg_colour_text,
                                  fg_colour_text);
            }

            break;

        case 2: // clear entire screen
        case 3:
            for (uint8_t y = 0; y < console_rows; y++) {
                for (uint8_t x = 0; x < console_cols; x++) {
                    text_console_putc(x, y, ' ', bg_colour_text,
                                      fg_colour_text);
                }
            }

            break;
    }
}

void console_text::erase_chars(unsigned int num) {
    if (cursor_x >= console_cols)
        return;

    if (num > console_cols - cursor_x)
        num = console_cols - cursor_x;

    for (unsigned int x = cursor_x; x < cursor_x + num; x++) {
        text_console_putc((uint8_t)x, (uint8_t)cursor_y, ' ',
                          bg_colour_text, fg_colour_text);
    }
}

void console_text::insert_chars(unsigned int num) {
    if (cursor_x >= console_cols)
        return;

    if (num > console_cols - cursor_x)
        num = console_cols - cursor_x;

    auto* row = &text_console[cursor_y * console_cols];

    memmove(&row[cursor_x + num], &row[cursor_x],
            (console_cols - cursor_x - num) * sizeof(uint16_t));

    for (unsigned int x = cursor_x; x < cursor_x + num; x++) {
        text_console_putc((uint8_t)x, (uint8_t)cursor_y, ' ',
                          bg_colour_text, fg_colour_text);
    }
}

void console_text::insert_lines(unsigned int num) {
    auto region_size = scroll_bottom - cursor_y + 1;

    if (num > region_size)
        num = region_size;

    memmove(&text_console[(cursor_y + num) * console_cols],
            &text_console[cursor_y * console_cols],
            (region_size - num) * console_cols * sizeof(uint16_t));

    for (unsigned int y = cursor_y; y < cursor_y + num; y++) {
        for (unsigned int x = 0; x < console_cols; x++) {
            text_console_putc((uint8_t)x, (uint8_t)y, ' ',
                              bg_colour_text, fg_colour_text);
        }
    }
}

void console_text::delete_lines(unsigned int num) {
    auto region_size = scroll_bottom - cursor_y + 1;

    if (num > region_size)
        num = region_size;

    memmove(&text_console[cursor_y * console_cols],
            &text_console[(cursor_y + num) * console_cols],
            (region_size - num) * console_cols * sizeof(uint16_t));

    for (unsigned int y = scroll_bottom - num + 1; y <= scroll_bottom; y++) {
        for (unsigned int x = 0; x < console_cols; x++) {
            text_console_putc((uint8_t)x, (uint8_t)y, ' ',
                              bg_colour_text, fg_colour_text);
        }
    }
}

void console_text::enter_alt_screen() {
    if (normal_text_backup)
        return;

    normal_text_backup = (uint16_t*)malloc(console_rows * console_cols * sizeof(uint16_t));
    if (!normal_text_backup)
        return;

    memcpy(normal_text_backup, text_console.data(),
           console_rows * console_cols * sizeof(uint16_t));

    normal_cursor_x = cursor_x;
    normal_cursor_y = cursor_y;
    normal_scroll_top = scroll_top;
    normal_scroll_bottom = scroll_bottom;

    for (unsigned int i = 0; i < console_rows * console_cols; i++) {
        text_console[i] = text_console_val(' ', bg_colour_text, fg_colour_text);
    }

    cursor_x = 0;
    cursor_y = 0;
    scroll_top = 0;
    scroll_bottom = console_rows - 1;

    flush_text_console();
    move_cursor();
}

void console_text::exit_alt_screen() {
    if (!normal_text_backup)
        return;

    memcpy(text_console.data(), normal_text_backup,
           console_rows * console_cols * sizeof(uint16_t));

    free(normal_text_backup);
    normal_text_backup = nullptr;

    cursor_x = normal_cursor_x;
    cursor_y = normal_cursor_y;
    scroll_top = normal_scroll_top;
    scroll_bottom = normal_scroll_bottom;

    flush_text_console();
    move_cursor();
}

void console_text::write_input_data(string_view s) {
    IO_STATUS_BLOCK iosb;

    if (server_handle == 0)
        return;

    while (!s.empty()) {
        auto status = NtWriteFile(server_handle, 0, nullptr, nullptr, &iosb,
                                  s.data(), (uint32_t)s.size(), nullptr,
                                  nullptr);
        if (status == nt_status::ALERTED)
            continue;
        else if (!success(status)) {
            print_stderr("NtWriteFile returned {}\n", status);
            return;
        }

        if (iosb.Information >= s.size())
            break;

        s = string_view(s.data() + iosb.Information,
                        s.size() - iosb.Information);
    }
}

void console_text::delete_chars(unsigned int num) {
    if (cursor_x >= console_cols)
        return;

    if (num > console_cols - cursor_x)
        num = console_cols - cursor_x;

    auto* row = &text_console[cursor_y * console_cols];

    memmove(&row[cursor_x], &row[cursor_x + num],
            (console_cols - cursor_x - num) * sizeof(uint16_t));

    for (unsigned int x = console_cols - num; x < console_cols; x++) {
        text_console_putc((uint8_t)x, (uint8_t)cursor_y, ' ',
                          bg_colour_text, fg_colour_text);
    }
}

export void recv_data_text(string_view s) {
    do_print(console_text_inst, s);
}

export span<uint16_t> init_text_console() {
    OBJECT_ATTRIBUTES oa;
    UNICODE_STRING us;
    NTSTATUS status;
    HANDLE sect;
    void* addr;
    size_t size, return_length;
    MN_SECTION_TEXT_CONSOLE_INFORMATION tc_info;

    static const u16string_view fn = u"\\dev\\text_console";

    us.Length = us.MaximumLength = (uint16_t)(fn.size() * sizeof(char16_t));
    us.Buffer = (char16_t*)fn.data();

    memset(&oa, 0, sizeof(oa));
    oa.Length = sizeof(OBJECT_ATTRIBUTES);
    oa.ObjectName = &us;

    status = NtOpenSection(&sect, SECTION_QUERY | SECTION_MAP_READ | SECTION_MAP_WRITE,
                           &oa);
    if (!success(status)) {
        print("NtOpenSection returned {}\n", status);
        return {};
    }

    status = NtQuerySection(sect, SECTION_INFORMATION_CLASS::MoxnoxTextConsoleInformation,
                            &tc_info, sizeof(tc_info), &return_length);
    if (!success(status)) {
        print("NtQuerySection returned {}\n", status);
        NtClose(sect);
        return {};
    }

    console_text_inst.console_cols = tc_info.cols;
    console_text_inst.console_rows = tc_info.rows;
    console_text_inst.scroll_bottom = console_text_inst.console_rows - 1;

    addr = nullptr;
    size = 0;

    status = NtMapViewOfSection(sect, NtCurrentProcess(), &addr, 0, 0, nullptr,
                                &size, SECTION_INHERIT::ViewUnmap, 0,
                                PAGE_READWRITE);
    if (!success(status)) {
        print("NtMapViewOfSection returned {}\n", status);
        NtClose(sect);
        return {};
    }

    // FIXME - unmap this at end of program

    console_text_inst.section = sect;

    console_text_inst.tab_stops = (bool*)malloc(console_text_inst.console_cols * sizeof(bool));
    if (!console_text_inst.tab_stops) {
        print("malloc failed\n");
        NtClose(sect);
        return {};
    }

    console_text_inst.tab_stops_count = console_text_inst.console_cols;

    for (unsigned int i = 0; i < console_text_inst.console_cols; i++) {
        console_text_inst.tab_stops[i] = i > 0 && i % 8 == 0;
    }

    return span((uint16_t*)addr, size / sizeof(uint16_t));
}
