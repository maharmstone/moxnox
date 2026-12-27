// SPDX-License-Identifier: GPL-2.0-only
module;

#include <stdint.h>
#include <string.h>
#include <span>
#include <string_view>
#include <mutex>
#include <atomic>

module trace;

import nt;
import chardev;
import print;
import handle;
import object_ref;
import moxnox_ioctls;
import kernel_images;
import list;
import rwsem;
import mem;
import config;
import process;
import secctl;
import token;
import disable_interrupts;
import cpu_block;
import smp;
import interrupts;

#ifdef __x86_64__
import apic;
#elifdef __aarch64__
import aarch64;
#endif

using namespace std;

struct image_trace_point {
    uint32_t rva_name;
    uint32_t rva_addr;
    uint32_t rva_handler;
};

struct active_trace_point {
    active_trace_point(kernel_image& img, image_trace_point& tp) : img(img), tp(tp) { }

    list_entry le;
    kernel_image& img;
    image_trace_point& tp;
};

class tracectl : public chardev {
public:
    tracectl() {
        write_signalled = false;
        exclusive = false;
    }

    nt_status read(span<const span<uint8_t>>, uint64_t&) override {
        return nt_status::NOT_SUPPORTED;
    }

    nt_status read_nonblock(span<const span<uint8_t>>, uint64_t&) override {
        return nt_status::NOT_SUPPORTED;
    }

    nt_status write(span<const span<const uint8_t>>, uint64_t&) override {
        return nt_status::NOT_SUPPORTED;
    }

    nt_status write_nonblock(span<const span<const uint8_t>>, uint64_t&) override {
        return nt_status::NOT_SUPPORTED;
    }

    nt_status ioctl(uint32_t code, span<const uint8_t> inbuf,
                    span<uint8_t> outbuf, uintptr_t& written,
                    ACCESS_MASK access_mask) override;
};

static rwsem trace_point_lock;
static list_entry active_trace_points = { &active_trace_points, &active_trace_points };

#ifdef __x86_64__
extern "C" {
    atomic<uint32_t> tracepoint_ipi_cpus_left;
}
#else
static atomic<uint32_t> tracepoint_ipi_cpus_left;
#endif

bool create_dev_tracectl() {
    auto pptr = new tracectl;
    if (!pptr) {
        print("new failed\n");
        return false;
    }

    auto p = object_ref{*pptr};

    auto status = name_object(p.get(), "tracectl");
    if (!success(status)) {
        print("name_object returned {}\n", status);
        return false;
    }

    return true;
}


#ifdef __x86_64__

static void send_tracepoint_ipi(uint8_t cpu_no) {
    tracepoint_ipi_cpus_left++;

    auto icr2 = (volatile uint32_t*)&local_apic[0x310];

    *icr2 = (*icr2 & 0x00ffffff) | ((uint32_t)cpu_ids[cpu_no] << 24);

    auto icr1 = (volatile uint32_t*)&local_apic[0x300];

    *icr1 = tracepoint_interrupt;

    while (*icr1 & (1 << 12)) { } // wait to clear
}

#elifdef __aarch64__

void tracepoint_isr() {
    __asm __volatile (
        "dsb ish\n"
        "isb\n"
    );

    tracepoint_ipi_cpus_left--;
}

static void send_tracepoint_ipi(uint8_t cpu_no) {
    auto& cb = *get_cpu_block();

    // FIXME - sending to multiple CPUs at once?

    tracepoint_ipi_cpus_left++;

    if (cb.gicc) { // GICv2
        auto& GICD_SGIR = *(volatile uint32_t*)(gicd + 0xf00);
        ARM64_GICD_SGIR sgir;

        sgir.value = 0;
        sgir.TargetListFilter = 0; // send IPI to specified CPU
        sgir.CPUTargetList = 1 << cpu_ids[cpu_no];
        sgir.SGIINTID = TRACEPOINT_SGI;

        GICD_SGIR = sgir.value;
    } else {
        ARM64_ICC_SGI1R sgir;
        ARM64_MPIDR mpidr;

        mpidr.value = cpu_ids[cpu_no];

        sgir.value = 0;
        sgir.IRM = 0; // only specified CPU
        sgir.INTID = TRACEPOINT_SGI;
        sgir.Aff3 = mpidr.Aff3;
        sgir.Aff2 = mpidr.Aff2;
        sgir.Aff1 = mpidr.Aff1;
        sgir.TargetList = 1 << mpidr.Aff0;

        __asm __volatile (
            "msr icc_sgi1r_el1, %x[res]"
            :
            : [res] "r" (sgir.value)
        );
    }
}

#endif

static void send_tracepoint_ipis() {
    lock_guard lock(ipi_lock);

    disable_preempt();

    auto& cb = *get_cpu_block();

    tracepoint_ipi_cpus_left = 1;

    for (uint8_t i = 0; i < num_cpus; i++) {
        if (i == cb.cpu_no)
            continue;

        send_tracepoint_ipi(i);
    }

    tracepoint_ipi_cpus_left--;

    while (tracepoint_ipi_cpus_left.load(memory_order_acquire) > 0) {
#ifdef __x86_64__
        __asm("pause");
#elifdef __aarch64__
        __asm("yield");
#endif
    }

    enable_preempt();
}

static nt_status do_enable_tracepoint(kernel_image& img, image_trace_point& tp) {
    auto atp = new active_trace_point(img, tp);
    if (!atp) {
        print("new failed\n");
        return nt_status::INSUFFICIENT_RESOURCES;
    }

    bool already_done = false;

    {
        lock_guard lock(trace_point_lock);

        for (auto le = active_trace_points.next; le != &active_trace_points; le = le->next) {
            auto& atp2 = containing_record<active_trace_point>(le);

            if (&atp2.tp == &tp) {
                already_done = true;
                break;
            }
        }

        if (!already_done) {
            insert_tail_list(active_trace_points, atp->le);

            auto addr = (uintptr_t)((uint8_t*)img.base_address + tp.rva_addr);

#ifdef __x86_64__
            auto write_byte = [](uintptr_t addr, uint8_t byte) {
                auto pa = va_to_pa_lookup(addr & ~(PAGE_SIZE - 1)) | (addr & (PAGE_SIZE - 1));

                *(uint8_t*)phys_address(pa) = byte;
            };

            int32_t delta = tp.rva_handler - tp.rva_addr - 5;

            write_byte(addr, 0xcc); // int 3
            send_tracepoint_ipis();

            write_byte(addr + 1, (uint8_t)(delta & 0xff));
            write_byte(addr + 2, (uint8_t)((delta >> 8) & 0xff));
            write_byte(addr + 3, (uint8_t)((delta >> 16) & 0xff));
            write_byte(addr + 4, (uint8_t)((delta >> 24) & 0xff));
            send_tracepoint_ipis();

            write_byte(addr, 0xe9); // jmp

            uint32_t eax;

            // serialize
            __asm__ __volatile__ (
                "cpuid\n\t"
                : "=a" (eax)
                : "a" (0)
                : "ebx", "ecx", "edx"
            );
#elifdef __aarch64__
            auto pa = va_to_pa_lookup(addr & ~(PAGE_SIZE - 1)) | (addr & (PAGE_SIZE - 1));
            auto delta = (int32_t)tp.rva_handler - (int32_t)tp.rva_addr;
            *(uint32_t*)phys_address(pa) = 0x14000000 | (((int32_t)delta >> 2) & 0x03ffffff); // b handler

            __asm __volatile (
                "dc cvau, %x[addr]\n\t"
                "dsb ish\n\t"
                "ic ivau, %x[addr]\n\t"
                "dsb ish\n\t"
                "isb\n\t"
                :
                : [addr] "r" (addr)
            );

            send_tracepoint_ipis();
#endif
        }
    }

    if (already_done) {
        delete atp;
        return nt_status::SUCCESS;
    }

    return nt_status::SUCCESS;
}

static nt_status image_enable_tracepoint(kernel_image& img, string_view name) {
    if (img.trace.empty())
        return nt_status::NOT_FOUND;

    auto tps = span((image_trace_point*)img.trace.data(), img.trace.size() / sizeof(image_trace_point));

    for (auto& tp : tps) {
        auto* tp_name = (char*)img.base_address + tp.rva_name;

        if (!memcmp(tp_name, name.data(), name.size()) && tp_name[name.size()] == 0)
            return do_enable_tracepoint(img, tp);
    }

    return nt_status::NOT_FOUND;
}

static nt_status enable_tracepoint(string_view name) {
    nt_status status;

    auto token = get_thread_token();
    auto& tk = static_cast<::token&>(token.get());

    if (!check_privilege(tk, trace_privilege))
        return nt_status::PRIVILEGE_NOT_HELD;

    if (name.empty())
        return nt_status::INVALID_PARAMETER;

    for (auto le = kernel_images.next; le != &kernel_images; le = le->next) {
        auto& img = containing_record<kernel_image>(le);

        status = image_enable_tracepoint(img, name);
        if (status != nt_status::NOT_FOUND)
            return status;
    }

    return nt_status::NOT_FOUND;
}

static nt_status disable_tracepoint(string_view name) {
    auto token = get_thread_token();
    auto& tk = static_cast<::token&>(token.get());

    if (!check_privilege(tk, trace_privilege))
        return nt_status::PRIVILEGE_NOT_HELD;

    if (name.empty())
        return nt_status::INVALID_PARAMETER;

    active_trace_point* atp = nullptr;

    {
        lock_guard lock(trace_point_lock);

        for (auto le = active_trace_points.next; le != &active_trace_points; le = le->next) {
            auto& atp2 = containing_record<active_trace_point>(le);

            auto* tp_name = (char*)atp2.img.base_address + atp2.tp.rva_name;

            if (!memcmp(tp_name, name.data(), name.size()) && tp_name[name.size()] == 0) {
                remove_entry_list(atp2.le);
                atp = &atp2;
                break;
            }
        }

        if (!atp)
            return nt_status::NOT_FOUND;

        auto addr = (uintptr_t)((uint8_t*)atp->img.base_address + atp->tp.rva_addr);

#ifdef __x86_64__
        auto write_byte = [](uintptr_t addr, uint8_t byte) {
            auto pa = va_to_pa_lookup(addr & ~(PAGE_SIZE - 1)) | (addr & (PAGE_SIZE - 1));

            *(uint8_t*)phys_address(pa) = byte;
        };

        write_byte(addr, 0xcc); // int 3
        send_tracepoint_ipis();

        write_byte(addr + 1, 0x1f);
        write_byte(addr + 2, 0x44);
        write_byte(addr + 3, 0x00);
        write_byte(addr + 4, 0x00);
        send_tracepoint_ipis();

        write_byte(addr, 0x0f);

        uint32_t eax;

        // serialize
        __asm__ __volatile__ (
            "cpuid\n\t"
            : "=a" (eax)
            : "a" (0)
            : "ebx", "ecx", "edx"
        );
#elifdef __aarch64__
        auto pa = va_to_pa_lookup(addr & ~(PAGE_SIZE - 1)) | (addr & (PAGE_SIZE - 1));
        *(uint32_t*)phys_address(pa) = 0xd503201f; // nop

        __asm __volatile (
            "dc cvau, %x[addr]\n\t"
            "dsb ish\n\t"
            "ic ivau, %x[addr]\n\t"
            "dsb ish\n\t"
            "isb\n\t"
            :
            : [addr] "r" (addr)
        );

        send_tracepoint_ipis();
#endif
    }

    delete atp;

    return nt_status::SUCCESS;
}

nt_status tracectl::ioctl(uint32_t code, span<const uint8_t> inbuf,
                          span<uint8_t> /*outbuf*/, uintptr_t& /*written*/,
                          ACCESS_MASK /*access_mask*/) {
    switch (code) {
        case IOCTL_MOXNOX_TRACECTL_ENABLE:
            return enable_tracepoint(string_view((char*)inbuf.data(), inbuf.size()));

        case IOCTL_MOXNOX_TRACECTL_DISABLE:
            return disable_tracepoint(string_view((char*)inbuf.data(), inbuf.size()));

        default:
            return nt_status::NOT_SUPPORTED;
    }
}

bool is_trace_point(uintptr_t addr) {
    auto pimg = get_kernel_image_from_address(addr);
    if (!pimg)
        return false;

    auto& img = *pimg;

    if (img.trace.empty())
        return false;

    auto rva = (uint32_t)(addr - (uintptr_t)img.base_address);

    auto tps = span((image_trace_point*)img.trace.data(), img.trace.size() / sizeof(image_trace_point));

    for (auto& tp : tps) {
        if (tp.rva_addr == rva)
            return true;
    }

    return false;
}
