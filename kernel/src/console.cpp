// SPDX-License-Identifier: GPL-2.0-only
module;

#include <string_view>
#include <array>
#include <span>
#include <stdint.h>

export module console;

import nt;
import object_ref;
import loaderblock;
import chardev;

using namespace std;

export array<uint8_t, 128> edid;

export bool have_edid;
export object_ref console_chardev;
export object_ref com1_pipe_handle;
export unsigned int console_cols; // FIXME
export bool userspace_started = false;
export object_ref framebuffer_section;

export enum class console_type {
#ifdef __x86_64__
    text,
#endif
    boot_framebuffer,
    other_framebuffer,
    other
};

export class console_chardev_wrapper : public chardev {
public:
    console_chardev_wrapper(chardev& c) : c(c) {
        c.acquire();
    }

    ~console_chardev_wrapper() {
        c.release();
    }

    nt_status read(span<const span<uint8_t>> v, uint64_t& read_bytes) override {
        return c.read(v, read_bytes);
    }

    nt_status read_nonblock(span<const span<uint8_t>> v, uint64_t& read_bytes) override {
        return c.read_nonblock(v, read_bytes);
    }

    nt_status write(span<const span<const uint8_t>> v, uint64_t& written_bytes) override;

    nt_status write_nonblock(span<const span<const uint8_t>> v, uint64_t& written_bytes) override {
        return c.write_nonblock(v, written_bytes);
    }

    chardev& c;
};

export enum console_type console_type;

export void early_print(string_view s);
export void very_early_print(string_view s);
export void safe_print(string_view s);
export bool init_fb_console();
export void copy_edid(loader_block* lb);

#ifdef __x86_64__
export bool init_console(const loader_block_framebuffer& fb,
                         const loader_block_text_console& tc);
#else
export bool init_console(const loader_block_framebuffer& fb);
#endif

