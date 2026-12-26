// SPDX-License-Identifier: GPL-2.0-only
module;

#include <span>
#include <cstring>
#include <mutex>
#include <bit>
#include <optional>
#include <algorithm>
#include <stdint.h>
#include <stddef.h>
#include "assert.h"

module mem;

import print;
import bsod;
import pe;
import thread;

#ifdef __x86_64__
import x86;
#endif

extern "C" uint8_t __image_base__[];

using namespace std;

struct page {
    page_state state;
    uint8_t order;

    union {
        struct {
            list_entry le;
        } free;
        struct {
            uint64_t refcount;
        } used;
        struct {
            void* cb;
            unsigned int index;
        } allocator;
        struct {
            list_entry le;
        } boot;
    };
};

static_assert(sizeof(struct page) == 24);

page* pages = (page*)0xfffffa0000000000;

static uint64_t* const vablock = (uint64_t*)0xfffffa4000000000;
uint64_t vablock_size;

static uint8_t* const initrd_addr = (uint8_t*)0xfffffa5000000000;

spinlock va_spinlock, mapping_spinlock;
static spinlock protect_page_spinlock;

list_entry folio_free_lists[MAX_FOLIO_ORDER + 1];
uint64_t free_folios[MAX_FOLIO_ORDER + 1];

static uint64_t slab_pages_used = 0, cache_pages_used = 0, used_pages = 0;
static uint64_t pte_pages_used = 0, process_memory_pages_used = 0;

list_entry boot_pages = { &boot_pages, &boot_pages };

#ifdef __aarch64__

static uint8_t attr_index_uncached, attr_index_write_combine;

#elifdef __x86_64__

uint8_t MAXPHYADDR = 36;

#endif

template<unsigned N, enum page_state S>
class allocator_folio {
public:
    template<bool no_lock> void* malloc();
    template<bool no_lock> void free(void* ptr);
};

template<unsigned N, unsigned P, enum page_state S>
struct allocator_cb;

template<unsigned N, unsigned P, enum page_state S>
class allocator {
public:
    template<bool no_lock> void* malloc();
    template<bool no_lock> void free(void* ptr);

    using cb_type = allocator_cb<N, P, S>;

    _spinlock<6> lock;
    list_entry control_blocks = { &control_blocks, &control_blocks };
    list_entry full_blocks = { &full_blocks, &full_blocks };
};

template<unsigned N, unsigned P, enum page_state S>
struct allocator_cb {
    allocator_cb() {
        memset(bitmap, 0, sizeof(bitmap));
    }

    template<bool no_lock> uint64_t malloc_pa();
    template<bool no_lock> void free(uint64_t index, ::allocator<N, P, S>& alloc);

    static constexpr unsigned int NUM_PAGES = N;
    static constexpr unsigned int PAGES_PER_BITMAP_BLOCK = P;
    static constexpr enum page_state page_state_type = S;

    list_entry le;
    bool full = false;
    uint64_t bitmap[NUM_PAGES / PAGES_PER_BITMAP_BLOCK];
    uint64_t pfns[NUM_PAGES];
};

allocator_folio<1, page_state::allocator_8k> alloc8k;
allocator_folio<0, page_state::allocator_4k> alloc4k;
::allocator<488, 32, page_state::allocator_2k> alloc2k;
::allocator<464, 16, page_state::allocator_1k> alloc1k;
::allocator<448, 8, page_state::allocator_512> alloc512;
::allocator<404, 4, page_state::allocator_256> alloc256;
::allocator<336, 2, page_state::allocator_128> alloc128;
::allocator<254, 1, page_state::allocator_64> alloc64;
// FIXME - alloc32, alloc16, alloc8?

static_assert(sizeof(decltype(alloc2k)::cb_type) <= PAGE_SIZE);
static_assert(sizeof(decltype(alloc1k)::cb_type) <= PAGE_SIZE);
static_assert(sizeof(decltype(alloc512)::cb_type) <= PAGE_SIZE);
static_assert(sizeof(decltype(alloc256)::cb_type) <= PAGE_SIZE);
static_assert(sizeof(decltype(alloc128)::cb_type) <= PAGE_SIZE);
static_assert(sizeof(decltype(alloc64)::cb_type) <= PAGE_SIZE);

static bool treat_as_free(enum mem_type type) {
    switch (type) {
        case mem_type::free:
        case mem_type::bootloader:
        case mem_type::paging_table:
            return true;

        default:
            return false;
    }
}

#ifdef __aarch64__
static bool map_page_with_scratch(uint64_t va, uint64_t pa, uint64_t& scratch_pa,
                                  uint64_t& scratch_pages, bool use_huge_pages) {
    auto pte0 = span((ARM64_HARDWARE_PTE*)ttbr1_el1_load(), PAGE_SIZE / sizeof(ARM64_HARDWARE_PTE));
    auto& p0 = pte0[(va & 0xff8000000000) >> 39];

    if (use_huge_pages) {
        assert(!(va & (HUGE_PAGE_SIZE - 1)));
        assert(!(pa & (HUGE_PAGE_SIZE - 1)));
    }

    if (!p0.valid) {
        if (scratch_pages == 0)
            return false;

        p0.valid = 1;
        p0.table_entry = 1;
        p0.AttrIndex = 0;
        p0.AP = ARM64_PTE_AP_EL1RW;
        p0.SH = 3; // inner shareable
        p0.AF = 1;
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wconversion"
        p0.pfn = scratch_pa >> PAGE_SHIFT;
#pragma GCC diagnostic pop

        memset((void*)(p0.pfn << PAGE_SHIFT), 0, PAGE_SIZE);

        scratch_pa += PAGE_SIZE;
        scratch_pages--;
    }

    auto pte1 = span((ARM64_HARDWARE_PTE*)(p0.pfn << PAGE_SHIFT), PAGE_SIZE / sizeof(ARM64_HARDWARE_PTE));
    auto& p1 = pte1[(va & 0x7fc0000000) >> 30];

    if (!p1.valid) {
        if (scratch_pages == 0)
            return false;

        p1.valid = 1;
        p1.table_entry = 1;
        p1.AttrIndex = 0;
        p1.AP = ARM64_PTE_AP_EL1RW;
        p1.SH = 3; // inner shareable
        p1.AF = 1;
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wconversion"
        p1.pfn = scratch_pa >> PAGE_SHIFT;
#pragma GCC diagnostic pop

        memset((void*)(p1.pfn << PAGE_SHIFT), 0, PAGE_SIZE);

        scratch_pa += PAGE_SIZE;
        scratch_pages--;
    }

    auto pte2 = span((ARM64_HARDWARE_PTE*)(p1.pfn << PAGE_SHIFT), PAGE_SIZE / sizeof(ARM64_HARDWARE_PTE));
    auto& p2 = pte2[(va & 0x3fe00000) >> 21];

    if (use_huge_pages) {
        p2.valid = 1;
        p2.table_entry = 0;
        p2.AttrIndex = attr_index_normal;
        p2.AP = ARM64_PTE_AP_EL1RW;
        p2.SH = 3; // inner shareable
        p2.AF = 1;
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wconversion"
        p2.pfn = pa >> PAGE_SHIFT;
#pragma GCC diagnostic pop
    } else {
        if (!p2.valid) {
            if (scratch_pages == 0)
                return false;

            p2.valid = 1;
            p2.table_entry = 1;
            p2.AttrIndex = 0;
            p2.AP = ARM64_PTE_AP_EL1RW;
            p2.SH = 3; // inner shareable
            p2.AF = 1;
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wconversion"
            p2.pfn = scratch_pa >> PAGE_SHIFT;
#pragma GCC diagnostic pop

            memset((void*)(p2.pfn << PAGE_SHIFT), 0, PAGE_SIZE);

            scratch_pa += PAGE_SIZE;
            scratch_pages--;
        }

        auto pte3 = span((ARM64_HARDWARE_PTE*)(p2.pfn << PAGE_SHIFT), PAGE_SIZE / sizeof(ARM64_HARDWARE_PTE));
        auto& p3 = pte3[(va & 0x1ff000) >> PAGE_SHIFT];

        p3.valid = 1;
        p3.table_entry = 1;
        p3.AttrIndex = attr_index_normal;
        p3.AP = ARM64_PTE_AP_EL1RW;
        p3.SH = 3; // inner shareable
        p3.AF = 1;
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wconversion"
        p3.pfn = pa >> PAGE_SHIFT;
#pragma GCC diagnostic pop
    }

    return true;
}
#elifdef __x86_64__
static bool map_page_with_scratch(uint64_t va, uint64_t pa, uint64_t& scratch_pa,
                                  uint64_t& scratch_pages, bool use_huge_pages) {
    auto pml4 = span((HARDWARE_PTE*)SELFMAP_PML4, 512);
    auto pdpt = span((HARDWARE_PTE*)(SELFMAP_PDPT | (((va & 0xff8000000000) >> 39) << PAGE_SHIFT)), 512);
    auto pdt = span((HARDWARE_PTE*)(SELFMAP_PDT | (((va & 0xffffc0000000) >> 30) << PAGE_SHIFT)), 512);
    auto pt = span((HARDWARE_PTE*)(SELFMAP | (((va & 0xffffffe00000) >> 21) << PAGE_SHIFT)), 512);

    if (use_huge_pages) {
        assert(!(va & (HUGE_PAGE_SIZE - 1)));
        assert(!(pa & (HUGE_PAGE_SIZE - 1)));
    }

    auto& pml4_entry = pml4[(va & 0xff8000000000) >> 39];

    if (!pml4_entry.p) {
        if (scratch_pages == 0)
            return false;

#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wconversion"
        pml4_entry.pfn = scratch_pa >> PAGE_SHIFT;
#pragma GCC diagnostic pop
        pml4_entry.p = 1;
        pml4_entry.w = 1;

        memset(pdpt.data(), 0, PAGE_SIZE);

        scratch_pa += PAGE_SIZE;
        scratch_pages--;
    }

    auto& pdpt_entry = pdpt[(va & 0x7fc0000000) >> 30];

    if (!pdpt_entry.p) {
        if (scratch_pages == 0)
            return false;

#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wconversion"
        pdpt_entry.pfn = scratch_pa >> PAGE_SHIFT;
#pragma GCC diagnostic pop
        pdpt_entry.p = 1;
        pdpt_entry.w = 1;

        memset(pdt.data(), 0, PAGE_SIZE);

        scratch_pa += PAGE_SIZE;
        scratch_pages--;
    }

    auto& pdt_entry = pdt[(va & 0x3fe00000) >> 21];

    if (use_huge_pages) {
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wconversion"
        pdt_entry.pfn = pa >> PAGE_SHIFT;
#pragma GCC diagnostic pop
        pdt_entry.p = 1;
        pdt_entry.w = 1;
        pdt_entry.xd = 1;
        pdt_entry.ps = 1;
    } else {
        if (!pdt_entry.p) {
            if (scratch_pages == 0)
                return false;

#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wconversion"
            pdt_entry.pfn = scratch_pa >> PAGE_SHIFT;
#pragma GCC diagnostic pop
            pdt_entry.p = 1;
            pdt_entry.w = 1;

            memset(pt.data(), 0, PAGE_SIZE);

            scratch_pa += PAGE_SIZE;
            scratch_pages--;
        }

        auto& pt_entry = pt[(va & 0x1ff000) >> PAGE_SHIFT];

#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wconversion"
        pt_entry.pfn = pa >> PAGE_SHIFT;
#pragma GCC diagnostic pop
        pt_entry.p = 1;
        pt_entry.w = 1;
        pt_entry.xd = 1;
    }

    return true;
}
#endif

void fragment_folio(uint64_t pfn, uint8_t desired_order) {
    uint8_t order = pages[pfn].order;

    // break folio into smaller pieces

    free_folios[order]--;

    remove_entry_list(pages[pfn].free.le);

    for (unsigned int i = 0; i < (unsigned int)(order - desired_order); i++) {
        auto pfn_first = pfn;

        pages[pfn].state = page_state::free;

        auto new_order = (uint8_t)(order - i - 1);
        auto num_pages = (uint64_t)1 << new_order;

        for (uint64_t j = 0; j < num_pages; j++) {
            pages[pfn].order = new_order;
            pfn++;
        }

        insert_tail_list(folio_free_lists[new_order], pages[pfn_first].free.le);
        free_folios[new_order]++;
    }

    pages[pfn].state = page_state::free;
    pages[pfn].order = desired_order;
    insert_tail_list(folio_free_lists[desired_order], pages[pfn].free.le);
    free_folios[desired_order]++;

    for (uint64_t j = 1; j < (uint64_t)1 << desired_order; j++) {
        pages[pfn + j].order = desired_order;
    }
}

#if 0
static void check_free_folios() {
    for (unsigned int i = 0; i <= MAX_FOLIO_ORDER; i++) {
        for (auto le = folio_free_lists[i].next; le != &folio_free_lists[i]; le = le->next) {
            auto& p = *(page*)((uint8_t*)le - offsetof(page, free.le));
            auto pfn = (uint64_t)(&p - pages);

            assert(p.state == page_state::free);
            assert(p.order == i);
            assert(p.free.le.prev->next == &p.free.le);
            assert(p.free.le.next->prev == &p.free.le);
            assert(!(pfn & ((1 << i) - 1)));
        }
    }
}
#endif

static bool page_state_is_refcounted(enum page_state state) {
    switch (state) {
        using enum page_state;

        case used:
        case cache:
        case process_memory:
            return true;

        default:
            return false;
    }
}

inline __attribute((always_inline)) uint64_t allocate_folio_no_lock(uint8_t order, enum page_state state) {
    for (unsigned int i = order; i <= MAX_FOLIO_ORDER; i++) {
        if (is_list_empty(folio_free_lists[i]))
            continue;

        auto& p = *(page*)((uint8_t*)folio_free_lists[i].next - offsetof(page, free.le));
        auto orig_pfn = (uint64_t)(&p - pages);
        uint64_t pfn;

        assert(p.state == page_state::free);
        assert(p.order == i);

        if (i == order)
            pfn = orig_pfn;
        else {
            fragment_folio(orig_pfn, order);

            pfn = orig_pfn + ((uint64_t)1 << i) - ((uint64_t)1 << order);
        }

        remove_entry_list(pages[pfn].free.le);
        pages[pfn].state = state;

        if (page_state_is_refcounted(state))
            pages[pfn].used.refcount = 1;

        free_folios[order]--;

        switch (state) {
            using enum page_state;

            case allocator_8k:
            case allocator_4k:
            case allocator_2k:
            case allocator_1k:
            case allocator_512:
            case allocator_256:
            case allocator_128:
            case allocator_64:
                slab_pages_used += 1 << order;
                break;

            case cache:
                cache_pages_used += 1 << order;
                break;

            case pte:
                pte_pages_used += 1 << order;
                break;

            case used:
                used_pages += 1 << order;
                break;

            case process_memory:
                process_memory_pages_used += 1 << order;
                break;

            default:
                break;
        }

        return pfn << PAGE_SHIFT;
    }

    return 0;
}

static void print_allocator_failure_message() {
    uint64_t free_pages = 0, slab_used, cache_used, local_used_pages, pte_used,
             process_memory_used;

    {
        lock_guard lock(pa_spinlock);

        for (unsigned int i = 0; i <= MAX_FOLIO_ORDER; i++) {
            free_pages += free_folios[i] << i;
        }

        slab_used = slab_pages_used;
        cache_used = cache_pages_used;
        local_used_pages = used_pages;
        pte_used = pte_pages_used;
        process_memory_used = process_memory_pages_used;
    }

    print("allocate_folio failed (free {}, SLAB {}, cache {}, used {}, PTEs {}, process memory {})\n",
          byte_size(free_pages << PAGE_SHIFT), byte_size(slab_used << PAGE_SHIFT),
          byte_size(cache_used << PAGE_SHIFT), byte_size(local_used_pages << PAGE_SHIFT),
          byte_size(pte_used << PAGE_SHIFT), byte_size(process_memory_used << PAGE_SHIFT));
}

template<bool no_lock>
uint64_t allocate_folio(uint8_t order, enum page_state state) {
    if constexpr (no_lock)
        return allocate_folio_no_lock(order, state);
    else {
        {
            lock_guard lock(pa_spinlock);

            auto ret = allocate_folio_no_lock(order, state);
            if (ret)
                return ret;
        }

        if (!get_current_thread()->in_allocator)
            print_allocator_failure_message();

        return 0;
    }
}

template uint64_t allocate_folio<true>(uint8_t, enum page_state);
template uint64_t allocate_folio<false>(uint8_t, enum page_state);

uint64_t allocate_page(enum page_state state) {
    return allocate_folio(0, state);
}

#ifdef __x86_64__
__attribute__((always_inline))
uint64_t inline __readcr3() {
    uint64_t ret;

    __asm__ __volatile__ (
        "mov\t%0, cr3"
        : "=r" (ret)
    );

    return ret;
}
#endif

#ifdef __aarch64__
template<bool no_lock>
bool map_page(uint64_t pa, uint64_t va, enum mapping_type type) {
    // FIXME - userspace addresses (ttbr0, AP)

    auto func = [&]() {
        auto& p0 = *(ARM64_HARDWARE_PTE*)phys_address(ttbr1_el1_load() | (((va & 0xff8000000000) >> 39) << 3));

        if (!p0.valid) {
            // FIXME - should there be an allocate_zeroed_page?
            auto page = allocate_folio<no_lock>(0, page_state::used);
            if (page == 0)
                return false;

            p0.valid = 1;
            p0.table_entry = 1;
            p0.AttrIndex = 0;
            p0.AP = ARM64_PTE_AP_EL1RW;
            p0.SH = 3; // inner shareable
            p0.AF = 1;
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wconversion"
            p0.pfn = page >> PAGE_SHIFT;
#pragma GCC diagnostic pop

            memset(phys_address(page), 0, PAGE_SIZE);
        }

        auto& p1 = *(ARM64_HARDWARE_PTE*)phys_address((p0.pfn << PAGE_SHIFT) | (((va & 0x7fc0000000) >> 30) << 3));

        if (!p1.valid) {
            auto page = allocate_folio<no_lock>(0, page_state::used);
            if (page == 0)
                return false;

            p1.valid = 1;
            p1.table_entry = 1;
            p1.AttrIndex = 0;
            p1.AP = ARM64_PTE_AP_EL1RW;
            p1.SH = 3; // inner shareable
            p1.AF = 1;
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wconversion"
            p1.pfn = page >> PAGE_SHIFT;
#pragma GCC diagnostic pop

            memset(phys_address(page), 0, PAGE_SIZE);
        }

        auto& p2 = *(ARM64_HARDWARE_PTE*)phys_address((p1.pfn << PAGE_SHIFT) | (((va & 0x3fe00000) >> 21) << 3));

        if (!p2.valid) {
            auto page = allocate_folio<no_lock>(0, page_state::used);
            if (page == 0)
                return false;

            p2.valid = 1;
            p2.table_entry = 1;
            p2.AttrIndex = 0;
            p2.AP = ARM64_PTE_AP_EL1RW;
            p2.SH = 3; // inner shareable
            p2.AF = 1;
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wconversion"
            p2.pfn = page >> PAGE_SHIFT;
#pragma GCC diagnostic pop

            memset(phys_address(page), 0, PAGE_SIZE);
        }

        if (type == mapping_type::reserved || type == mapping_type::no_access)
            return false;

        auto& p3 = *(ARM64_HARDWARE_PTE*)phys_address((p2.pfn << PAGE_SHIFT) | (((va & 0x1ff000) >> 12) << 3));

        memset(&p3, 0, sizeof(p3));

        p3.valid = 1;
        p3.table_entry = 1;

        p3.SH = 3; // inner shareable
        p3.AF = 1;
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wconversion"
        p3.pfn = pa >> PAGE_SHIFT;
#pragma GCC diagnostic pop

        switch (type) {
            case mapping_type::read_write:
                p3.AP = ARM64_PTE_AP_EL1RW;
                p3.PXN = 1;
                p3.AttrIndex = attr_index_normal;
            break;

            case mapping_type::read_only:
                p3.AP = ARM64_PTE_AP_EL1RO;
                p3.PXN = 1;
                p3.AttrIndex = attr_index_normal;
            break;

            case mapping_type::read_execute:
                p3.AP = ARM64_PTE_AP_EL1RO;
                p3.AttrIndex = attr_index_normal;
            break;

            case mapping_type::read_write_execute:
                p3.AP = ARM64_PTE_AP_EL1RW;
                p3.AttrIndex = attr_index_normal;
            break;

            case mapping_type::no_cache:
                p3.AP = ARM64_PTE_AP_EL1RW;
                p3.PXN = 1;
                p3.AttrIndex = attr_index_uncached; // nGnRnE device memory
            break;

            case mapping_type::write_combine:
                p3.AP = ARM64_PTE_AP_EL1RW;
                p3.PXN = 1;
                p3.AttrIndex = attr_index_write_combine;
            break;

            case mapping_type::reserved:
            case mapping_type::no_access:
                unreachable();
        }

        __asm __volatile (
            "dsb ishst\n"
            "tlbi vae1is, %x[res]\n"
            "dsb ish\n"
            "isb\n"
            :
            : [res] "r" ((va >> PAGE_SHIFT) & 0xfffffffffff)
            : "memory"
        );

        return true;
    };

    if constexpr (no_lock)
        return func();
    else {
        lock_guard lock(mapping_spinlock);
        return func();
    }
}
#elifdef __x86_64__
template<bool>
bool map_page(uint64_t pa, uint64_t va, enum mapping_type type) {
    if (pa >= (uint64_t)1 << MAXPHYADDR) // out of range
        return false;

    lock_guard lock(mapping_spinlock);

    auto pml4_entry_ptr = (volatile uint64_t*)phys_address((__readcr3() & 0xfffffffffffff000) | (((va & 0xff8000000000) >> 39) << 3));

    auto pml4_entry = bit_cast<HARDWARE_PTE>(*pml4_entry_ptr);

    if (!pml4_entry.p) {
        uint64_t page = allocate_page(); // FIXME - should there be an allocate_zeroed_page?
        if (page == 0)
            return false;

        pml4_entry.pfn = (page >> PAGE_SHIFT) & PFN_MASK;
        pml4_entry.p = 1;
        pml4_entry.w = 1;
        pml4_entry.u = va & 0x8000000000000000 ? 0 : 1;

        memset(phys_address(page), 0, PAGE_SIZE);

        *pml4_entry_ptr = bit_cast<uint64_t>(pml4_entry);
    }

    uint64_t pfn = pml4_entry.pfn;
    auto pdpt_entry_ptr = (volatile uint64_t*)phys_address((pfn << PAGE_SHIFT) | (((va & 0x7fc0000000) >> 30) << 3));

    auto pdpt_entry = bit_cast<HARDWARE_PTE>(*pdpt_entry_ptr);

    if (!pdpt_entry.p) {
        uint64_t page = allocate_page();
        if (page == 0)
            return false;

        pdpt_entry.pfn = (page >> PAGE_SHIFT) & PFN_MASK;
        pdpt_entry.p = 1;
        pdpt_entry.w = 1;
        pdpt_entry.u = va & 0x8000000000000000 ? 0 : 1;

        memset(phys_address(page), 0, PAGE_SIZE);

        *pdpt_entry_ptr = bit_cast<uint64_t>(pdpt_entry);
    }

    pfn = pdpt_entry.pfn;
    auto pdt_entry_ptr = (volatile uint64_t*)phys_address((pfn << PAGE_SHIFT) | (((va & 0x3fe00000) >> 21) << 3));

    auto pdt_entry = bit_cast<HARDWARE_PTE>(*pdt_entry_ptr);

    if (!pdt_entry.p) {
        uint64_t page = allocate_page();
        if (page == 0)
            return false;

        pdt_entry.pfn = (page >> PAGE_SHIFT) & PFN_MASK;
        pdt_entry.p = 1;
        pdt_entry.w = 1;
        pdt_entry.u = va & 0x8000000000000000 ? 0 : 1;

        memset(phys_address(page), 0, PAGE_SIZE);

        *pdt_entry_ptr = bit_cast<uint64_t>(pdt_entry);
    }

    pfn = pdt_entry.pfn;
    auto pt_entry_ptr = (volatile uint64_t*)phys_address((pfn << PAGE_SHIFT) | (((va & 0x1ff000) >> 12) << 3));

    HARDWARE_PTE pt_entry;

    memset(&pt_entry, 0, sizeof(pt_entry));

    pt_entry.pfn = (pa >> PAGE_SHIFT) & PFN_MASK;
    pt_entry.p = 1;

    switch (type) {
        case mapping_type::no_access:
            pt_entry.xd = 1;
        break;

        case mapping_type::read_write:
            pt_entry.xd = 1;
            pt_entry.w = 1;
        break;

        case mapping_type::read_only:
            pt_entry.xd = 1;
        break;

        case mapping_type::read_execute:
        break;

        case mapping_type::read_write_execute:
            pt_entry.w = 1;
        break;

        case mapping_type::no_cache:
            pt_entry.xd = 1;
            pt_entry.w = 1;
            pt_entry.pcd = 1;
        break;

        case mapping_type::write_combine:
            pt_entry.xd = 1;
            pt_entry.w = 1;
            pt_entry.ps = 1;
            pt_entry.pcd = 1;
        break;

        case mapping_type::reserved:
            return false;
    }

    pt_entry.u = (type == mapping_type::no_access || va & 0x8000000000000000) ? 0 : 1;

    *pt_entry_ptr = bit_cast<uint64_t>(pt_entry);

    return true;
}
#endif

template bool map_page<true>(uint64_t pa, uint64_t va, enum mapping_type type);
template bool map_page<false>(uint64_t pa, uint64_t va, enum mapping_type type);

static bool map_memblock(uint64_t pa, uint64_t num_pages, uint64_t& scratch_pages,
                         bool use_huge_pages) {
    uint64_t scratch_pa = pa + (num_pages << PAGE_SHIFT);
    uint64_t va = (uintptr_t)pages;

    va += (first_pfn * sizeof(page)) & ~(PAGE_SIZE - 1);

    if (use_huge_pages) {
        va &= ~(HUGE_PAGE_SIZE - 1);

        while (num_pages > 0) {
            if (!map_page_with_scratch(va, pa, scratch_pa, scratch_pages, true))
                return false;

            va += HUGE_PAGE_SIZE;
            pa += HUGE_PAGE_SIZE;
            num_pages -= 1 << (HUGE_PAGE_SHIFT - PAGE_SHIFT);
        }
    } else {
        while (num_pages > 0) {
            if (!map_page_with_scratch(va, pa, scratch_pa, scratch_pages, false))
                return false;

            va += PAGE_SIZE;
            pa += PAGE_SIZE;
            num_pages--;
        }
    }

    return true;
}

static void mark_mem_as_free(uint64_t pa, size_t len, bool skip_spinlock) {
    uint64_t pfn = pa >> PAGE_SHIFT;
    uint64_t num_pages = len >> PAGE_SHIFT;

    auto func = [&]() {
        for (uint64_t i = 0; i < num_pages; i++) {
            if (pages[pfn].state == page_state::boot)
                remove_entry_list(pages[pfn].boot.le);

            if (pages[pfn].state != page_state::free) {
                insert_tail_list(folio_free_lists[0], pages[pfn].free.le);
                pages[pfn].state = page_state::free;
                free_folios[0]++;
            }

            pfn++;
        }
    };

    if (skip_spinlock)
        func();
    else {
        lock_guard lock(pa_spinlock);
        func();
    }
}

static void mark_mem_as_used(uint64_t pa, size_t len) {
    uint64_t pfn = pa >> PAGE_SHIFT;
    uint64_t num_pages = len >> PAGE_SHIFT;

    // not getting pa_spinlock as interrupts not setup yet

    for (uint64_t i = 0; i < num_pages; i++) {
        if (pages[pfn].state == page_state::free) {
            remove_entry_list(pages[pfn].free.le);
            pages[pfn].state = page_state::used;
            free_folios[0]--;
        } else if (pages[pfn].state == page_state::boot) {
            remove_entry_list(pages[pfn].boot.le);
            pages[pfn].state = page_state::used;
        }

        pfn++;
    }
}

#ifdef __aarch64__
void free_lower_half_mappings(uint64_t tcr) {
    auto ttbr0 = ttbr0_el1_load();
    auto pte0 = (ARM64_HARDWARE_PTE*)phys_address(ttbr0);
    ARM64_TCR_EL1 t;
    size_t num_top_entries;

    t.value = tcr;

    num_top_entries = 1 << (25 - t.T0SZ);

    auto check_pfn = [](uint64_t pfn) -> bool {
        if (pfn < first_pfn || pfn >= total_pages)
            return false;

        if (pages[pfn].state != page_state::boot)
            return false;

        return true;
    };

    for (size_t i = 0; i < num_top_entries; i++) {
        auto& p1 = pte0[i];

        if (!p1.valid || !check_pfn(p1.pfn))
            continue;

        auto pte1 = span((ARM64_HARDWARE_PTE*)phys_address((uint64_t)p1.pfn << PAGE_SHIFT), PAGE_SIZE / sizeof(ARM64_HARDWARE_PTE));

        for (auto& p2 : pte1) {
            if (!p2.valid || !p2.table_entry || !check_pfn(p2.pfn))
                continue;

            auto pte2 = span((ARM64_HARDWARE_PTE*)phys_address((uint64_t)p2.pfn << PAGE_SHIFT), PAGE_SIZE / sizeof(ARM64_HARDWARE_PTE));

            for (auto& p3 : pte2) {
                if (!p3.valid || !p3.table_entry || !check_pfn(p3.pfn))
                    continue;

                mark_mem_as_free((uint64_t)p3.pfn << PAGE_SHIFT, PAGE_SIZE, false);
            }

            mark_mem_as_free((uint64_t)p2.pfn << PAGE_SHIFT, PAGE_SIZE, false);
        }

        mark_mem_as_free((uint64_t)p1.pfn << PAGE_SHIFT, PAGE_SIZE, false);
    }

    mark_mem_as_free(ttbr0, PAGE_SIZE, false);
}

void mark_lower_half_writable(uint64_t tcr) {
    auto ttbr0 = ttbr0_el1_load();
    auto pte0 = (ARM64_HARDWARE_PTE*)phys_address(ttbr0);
    ARM64_TCR_EL1 t;
    size_t num_top_entries;

    t.value = tcr;

    num_top_entries = 1 << (25 - t.T0SZ);

    auto check_pfn = [](uint64_t pfn) -> bool {
        if (pfn < first_pfn || pfn >= total_pages)
            return false;

        if (pages[pfn].state != page_state::boot)
            return false;

        return true;
    };

    for (size_t i = 0; i < num_top_entries; i++) {
        auto& p1 = pte0[i];

        if (!p1.valid || !check_pfn(p1.pfn))
            continue;

        auto pte1 = span((ARM64_HARDWARE_PTE*)phys_address((uint64_t)p1.pfn << PAGE_SHIFT), PAGE_SIZE / sizeof(ARM64_HARDWARE_PTE));

        for (auto& p2 : pte1) {
            if (!p2.valid)
                continue;

            if (!p2.table_entry) {
                p2.AP = ARM64_PTE_AP_EL1RW;
                continue;
            }

            if (!check_pfn(p2.pfn))
                continue;

            auto pte2 = span((ARM64_HARDWARE_PTE*)phys_address((uint64_t)p2.pfn << PAGE_SHIFT), PAGE_SIZE / sizeof(ARM64_HARDWARE_PTE));

            for (auto& p3 : pte2) {
                if (!p3.valid)
                    continue;

                if (!p3.table_entry) {
                    p3.AP = ARM64_PTE_AP_EL1RW;
                    continue;
                }

                if (!check_pfn(p3.pfn))
                    continue;

                auto pte3 = span((ARM64_HARDWARE_PTE*)phys_address((uint64_t)p3.pfn << PAGE_SHIFT), PAGE_SIZE / sizeof(ARM64_HARDWARE_PTE));

                for (auto& p4 : pte3) {
                    if (!p4.valid)
                        continue;

                    p4.AP = ARM64_PTE_AP_EL1RW;
                }
            }
        }
    }

    __asm __volatile (
        "tlbi vmalle1\n"
        "dsb ish\n"
        "isb\n"
    );
}

#elifdef __x86_64__
void free_lower_half_mappings() {
    auto cr3 = __readcr3();
    auto pml4 = span((HARDWARE_PTE*)phys_address(cr3 & ~(PAGE_SIZE - 1)), 512);

    for (unsigned int i = 0; i < 256; i++) {
        auto& p1 = pml4[i];

        if (p1.p) {
            auto pdpt = span((HARDWARE_PTE*)phys_address((uint64_t)p1.pfn << PAGE_SHIFT), 512);

            for (unsigned int j = 0; j < pdpt.size(); j++) {
                auto& p2 = pdpt[j];

                if (p2.p) {
                    auto pdt = span((HARDWARE_PTE*)phys_address((uint64_t)p2.pfn << PAGE_SHIFT), 512);

                    for (unsigned int k = 0; k < pdt.size(); k++) {
                        auto& p3 = pdt[k];

                        if (p3.p)
                            mark_mem_as_free((uint64_t)p3.pfn << PAGE_SHIFT, PAGE_SIZE, false);
                    }

                    mark_mem_as_free((uint64_t)p2.pfn << PAGE_SHIFT, PAGE_SIZE, false);
                }
            }

            mark_mem_as_free((uint64_t)p1.pfn << PAGE_SHIFT, PAGE_SIZE, false);
            *(uint64_t*)&p1 = 0;
        }
    }

    // make sure mappings updated
    __asm __volatile(
        "mov rax, cr3\n"
        "mov cr3, rax\n"
        :
        :
        : "rax"
    );
}
#endif

static uint8_t find_max_order(uint64_t pfn) {
    auto ret = (uint8_t)countr_zero(pfn);
    if (ret == 0)
        return 0;

    if (ret > MAX_FOLIO_ORDER)
        ret = MAX_FOLIO_ORDER;

    // make sure doesn't overflow end
    if (pfn + (1 << ret) >= total_pages) {
        auto tmp = (uint64_t)(total_pages - pfn);

        ret = (uint8_t)((sizeof(uint64_t) * 8) - (uint8_t)countl_zero(tmp) - 1);
    }

    return ret;
}

void setup_folios() {
    lock_guard lock(pa_spinlock);

    uint64_t start_pfn = first_pfn;

    if (start_pfn % 2)
        start_pfn++;

    for (uint64_t i = start_pfn; i < total_pages; i += 2) {
        if (pages[i].state != page_state::free)
            continue;

        auto max_order = find_max_order(i);
        if (max_order == 0)
            continue;

        uint64_t run_length = 1;

        for (uint64_t j = 1; j < (uint64_t)1 << max_order; j++) {
            if (pages[i + j].state == page_state::free)
                run_length++;
            else
                break;
        }

        if (run_length == 1)
            continue;

        auto order = (uint8_t)((sizeof(uint64_t) * 8) - (uint8_t)countl_zero(run_length) - 1);

        run_length = 1 << order;

        for (uint64_t j = 0; j < run_length; j++) {
            pages[i + j].order = order;

            if (j != 0)
                pages[i + j].state = page_state::folio_following;

            remove_entry_list(pages[i + j].free.le);
        }

        insert_tail_list(folio_free_lists[order], pages[i].free.le);

        free_folios[order]++;
        free_folios[0] -= 1 << order;

        i += run_length - 2;
    }
}

#ifdef __aarch64__

static bool map_physical_giga_page(uint64_t addr) {
    static const size_t PTES_PER_PAGE = PAGE_SIZE / sizeof(ARM64_HARDWARE_PTE);

    uint64_t va = PHYS_MEMORY + addr;
    auto pte0 = span((ARM64_HARDWARE_PTE*)ttbr1_el1_load(), PTES_PER_PAGE);
    auto& p0 = pte0[(va & 0xff8000000000) >> 39];

    if (!p0.valid) {
        auto pa = allocate_folio<true>(0, page_state::used);
        if (!pa)
            return false;

        p0.valid = 1;
        p0.table_entry = 1;
        p0.AttrIndex = 0;
        p0.AP = ARM64_PTE_AP_EL1RW;
        p0.SH = 3; // inner shareable
        p0.AF = 1;
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wconversion"
        p0.pfn = pa >> PAGE_SHIFT;
#pragma GCC diagnostic pop

        memset((void*)(p0.pfn << PAGE_SHIFT), 0, PAGE_SIZE);
    }

    auto pte1 = span((ARM64_HARDWARE_PTE*)(p0.pfn << PAGE_SHIFT), PTES_PER_PAGE);
    auto& p1 = pte1[(va & 0x7fc0000000) >> 30];

    p1.valid = 1;
    p1.table_entry = 0;
    p1.AttrIndex = attr_index_normal;
    p1.AP = ARM64_PTE_AP_EL1RW;
    p1.SH = 3; // inner shareable
    p1.AF = 1;
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wconversion"
    p1.pfn = addr >> PAGE_SHIFT;
#pragma GCC diagnostic pop
    p1.PXN = 1;

    return true;
}

static bool map_physical_huge_page(uint64_t addr) {
    static const size_t PTES_PER_PAGE = PAGE_SIZE / sizeof(ARM64_HARDWARE_PTE);

    uint64_t va = PHYS_MEMORY + addr;
    auto pte0 = span((ARM64_HARDWARE_PTE*)ttbr1_el1_load(), PTES_PER_PAGE);
    auto& p0 = pte0[(va & 0xff8000000000) >> 39];

    if (!p0.valid) {
        auto pa = allocate_folio<true>(0, page_state::used);
        if (!pa)
            return false;

        p0.valid = 1;
        p0.table_entry = 1;
        p0.AttrIndex = 0;
        p0.AP = ARM64_PTE_AP_EL1RW;
        p0.SH = 3; // inner shareable
        p0.AF = 1;
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wconversion"
        p0.pfn = pa >> PAGE_SHIFT;
#pragma GCC diagnostic pop

        memset((void*)(p0.pfn << PAGE_SHIFT), 0, PAGE_SIZE);
    }

    auto pte1 = span((ARM64_HARDWARE_PTE*)(p0.pfn << PAGE_SHIFT), PTES_PER_PAGE);
    auto& p1 = pte1[(va & 0x7fc0000000) >> 30];

    if (!p1.value) {
        auto pa = allocate_folio<true>(0, page_state::used);
        if (!pa)
            return false;

        p1.valid = 1;
        p1.table_entry = 1;
        p1.AttrIndex = 0;
        p1.AP = ARM64_PTE_AP_EL1RW;
        p1.SH = 3; // inner shareable
        p1.AF = 1;
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wconversion"
        p1.pfn = pa >> PAGE_SHIFT;
#pragma GCC diagnostic pop

        memset((void*)(p1.pfn << PAGE_SHIFT), 0, PAGE_SIZE);
    }

    auto pte2 = span((ARM64_HARDWARE_PTE*)(p1.pfn << PAGE_SHIFT), PTES_PER_PAGE);
    auto& p2 = pte2[(va & 0x3fe00000) >> 21];

    p2.valid = 1;
    p2.table_entry = 0;
    p2.AttrIndex = attr_index_normal;
    p2.AP = ARM64_PTE_AP_EL1RW;
    p2.SH = 3; // inner shareable
    p2.AF = 1;
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wconversion"
    p2.pfn = addr >> PAGE_SHIFT;
#pragma GCC diagnostic pop
    p2.PXN = 1;

    return true;
}

static bool map_physical_page(uint64_t addr) {
    static const size_t PTES_PER_PAGE = PAGE_SIZE / sizeof(ARM64_HARDWARE_PTE);

    uint64_t va = PHYS_MEMORY + addr;
    auto pte0 = span((ARM64_HARDWARE_PTE*)ttbr1_el1_load(), PTES_PER_PAGE);
    auto& p0 = pte0[(va & 0xff8000000000) >> 39];

    if (!p0.valid) {
        auto pa = allocate_folio<true>(0, page_state::used);
        if (!pa)
            return false;

        p0.valid = 1;
        p0.table_entry = 1;
        p0.AttrIndex = 0;
        p0.AP = ARM64_PTE_AP_EL1RW;
        p0.SH = 3; // inner shareable
        p0.AF = 1;
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wconversion"
        p0.pfn = pa >> PAGE_SHIFT;
#pragma GCC diagnostic pop

        memset((void*)(p0.pfn << PAGE_SHIFT), 0, PAGE_SIZE);
    }

    auto pte1 = span((ARM64_HARDWARE_PTE*)(p0.pfn << PAGE_SHIFT), PTES_PER_PAGE);
    auto& p1 = pte1[(va & 0x7fc0000000) >> 30];

    if (!p1.value) {
        auto pa = allocate_folio<true>(0, page_state::used);
        if (!pa)
            return false;

        p1.valid = 1;
        p1.table_entry = 1;
        p1.AttrIndex = 0;
        p1.AP = ARM64_PTE_AP_EL1RW;
        p1.SH = 3; // inner shareable
        p1.AF = 1;
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wconversion"
        p1.pfn = pa >> PAGE_SHIFT;
#pragma GCC diagnostic pop

        memset((void*)(p1.pfn << PAGE_SHIFT), 0, PAGE_SIZE);
    }

    auto pte2 = span((ARM64_HARDWARE_PTE*)(p1.pfn << PAGE_SHIFT), PTES_PER_PAGE);
    auto& p2 = pte2[(va & 0x3fe00000) >> 21];

    if (!p2.value) {
        auto pa = allocate_folio<true>(0, page_state::used);
        if (!pa)
            return false;

        p2.valid = 1;
        p2.table_entry = 1;
        p2.AttrIndex = 0;
        p2.AP = ARM64_PTE_AP_EL1RW;
        p2.SH = 3; // inner shareable
        p2.AF = 1;
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wconversion"
        p2.pfn = pa >> PAGE_SHIFT;
#pragma GCC diagnostic pop

        memset((void*)(p2.pfn << PAGE_SHIFT), 0, PAGE_SIZE);
    }

    auto pte3 = span((ARM64_HARDWARE_PTE*)(p2.pfn << PAGE_SHIFT), PTES_PER_PAGE);
    auto& p3 = pte3[(va & 0x1ff000) >> 12];

    p3.valid = 1;
    p3.table_entry = 1;
    p3.AttrIndex = attr_index_normal;
    p3.AP = ARM64_PTE_AP_EL1RW;
    p3.SH = 3; // inner shareable
    p3.AF = 1;
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wconversion"
    p3.pfn = addr >> PAGE_SHIFT;
#pragma GCC diagnostic pop
    p3.PXN = 1;

    return true;
}

#elifdef __x86_64__

static bool map_physical_giga_page(uint64_t addr) {
    static const size_t PTES_PER_PAGE = PAGE_SIZE / sizeof(HARDWARE_PTE);

    uint64_t va = PHYS_MEMORY + addr;
    auto pml4 = span((HARDWARE_PTE*)SELFMAP_PML4, PTES_PER_PAGE);
    auto& pml4_entry = pml4[(va & 0xff8000000000) >> 39];
    auto pdpt = span((HARDWARE_PTE*)(SELFMAP_PDPT | (((va & 0xff8000000000) >> 39) << PAGE_SHIFT)), PTES_PER_PAGE);

    if (!pml4_entry.p) {
        auto pa = allocate_folio<true>(0, page_state::used);
        if (!pa)
            return false;

#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wconversion"
        pml4_entry.pfn = pa >> PAGE_SHIFT;
#pragma GCC diagnostic pop
        pml4_entry.p = 1;
        pml4_entry.w = 1;

        memset(pdpt.data(), 0, pdpt.size_bytes());
    }

    auto& pdpt_entry = pdpt[(va & 0x7fc0000000) >> 30];

#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wconversion"
    pdpt_entry.pfn = addr >> PAGE_SHIFT;
#pragma GCC diagnostic pop
    pdpt_entry.p = 1;
    pdpt_entry.w = 1;
    pdpt_entry.ps = 1;

    return true;
}

static bool map_physical_huge_page(uint64_t addr) {
    static const size_t PTES_PER_PAGE = PAGE_SIZE / sizeof(HARDWARE_PTE);

    uint64_t va = PHYS_MEMORY + addr;
    auto pml4 = span((HARDWARE_PTE*)SELFMAP_PML4, PTES_PER_PAGE);
    auto& pml4_entry = pml4[(va & 0xff8000000000) >> 39];
    auto pdpt = span((HARDWARE_PTE*)(SELFMAP_PDPT | (((va & 0xff8000000000) >> 39) << PAGE_SHIFT)), PTES_PER_PAGE);
    auto pdt = span((HARDWARE_PTE*)(SELFMAP_PDT | (((va & 0xffffc0000000) >> 30) << PAGE_SHIFT)), PTES_PER_PAGE);

    if (!pml4_entry.p) {
        auto pa = allocate_folio<true>(0, page_state::used);
        if (!pa)
            return false;

#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wconversion"
        pml4_entry.pfn = pa >> PAGE_SHIFT;
#pragma GCC diagnostic pop
        pml4_entry.p = 1;
        pml4_entry.w = 1;

        memset(pdpt.data(), 0, pdpt.size_bytes());
    }

    auto& pdpt_entry = pdpt[(va & 0x7fc0000000) >> 30];

    if (!pdpt_entry.p) {
        auto pa = allocate_folio<true>(0, page_state::used);
        if (!pa)
            return false;

#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wconversion"
        pdpt_entry.pfn = pa >> PAGE_SHIFT;
#pragma GCC diagnostic pop
        pdpt_entry.p = 1;
        pdpt_entry.w = 1;

        memset(pdt.data(), 0, pdt.size_bytes());
    }

    auto& pdt_entry = pdt[(va & 0x3fe00000) >> 21];

#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wconversion"
    pdt_entry.pfn = addr >> PAGE_SHIFT;
#pragma GCC diagnostic pop
    pdt_entry.p = 1;
    pdt_entry.w = 1;
    pdt_entry.ps = 1;

    return true;
}

static bool map_physical_page(uint64_t addr) {
    static const size_t PTES_PER_PAGE = PAGE_SIZE / sizeof(HARDWARE_PTE);

    uint64_t va = PHYS_MEMORY + addr;
    auto pml4 = span((HARDWARE_PTE*)SELFMAP_PML4, PTES_PER_PAGE);
    auto& pml4_entry = pml4[(va & 0xff8000000000) >> 39];
    auto pdpt = span((HARDWARE_PTE*)(SELFMAP_PDPT | (((va & 0xff8000000000) >> 39) << PAGE_SHIFT)), PTES_PER_PAGE);
    auto pdt = span((HARDWARE_PTE*)(SELFMAP_PDT | (((va & 0xffffc0000000) >> 30) << PAGE_SHIFT)), PTES_PER_PAGE);
    auto pt = span((HARDWARE_PTE*)(SELFMAP | (((va & 0xffffffe00000) >> 21) << PAGE_SHIFT)), PTES_PER_PAGE);

    if (!pml4_entry.p) {
        auto pa = allocate_folio<true>(0, page_state::used);
        if (!pa)
            return false;

#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wconversion"
        pml4_entry.pfn = pa >> PAGE_SHIFT;
#pragma GCC diagnostic pop
        pml4_entry.p = 1;
        pml4_entry.w = 1;

        memset(pdpt.data(), 0, pdpt.size_bytes());
    }

    auto& pdpt_entry = pdpt[(va & 0x7fc0000000) >> 30];

    if (!pdpt_entry.p) {
        auto pa = allocate_folio<true>(0, page_state::used);
        if (!pa)
            return false;

#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wconversion"
        pdpt_entry.pfn = pa >> PAGE_SHIFT;
#pragma GCC diagnostic pop
        pdpt_entry.p = 1;
        pdpt_entry.w = 1;

        memset(pdt.data(), 0, pdt.size_bytes());
    }

    auto& pdt_entry = pdt[(va & 0x3fe00000) >> 21];

    if (!pdt_entry.p) {
        auto pa = allocate_folio<true>(0, page_state::used);
        if (!pa)
            return false;

#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wconversion"
        pdt_entry.pfn = pa >> PAGE_SHIFT;
#pragma GCC diagnostic pop
        pdt_entry.p = 1;
        pdt_entry.w = 1;

        memset(pt.data(), 0, pt.size_bytes());
    }

    auto& pt_entry = pt[(va & 0x1ff000) >> 12];

#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wconversion"
    pt_entry.pfn = addr >> PAGE_SHIFT;
#pragma GCC diagnostic pop
    pt_entry.p = 1;
    pt_entry.w = 1;

    return true;
}

#endif

static bool map_physical_memory(span<const map_entry> map_entries) {
    array<pair<uint64_t, uint64_t>, 256> map;
    size_t num_map = 0;

    static const size_t GIGA_PAGE = 0x40000000;
    static const size_t HUGE_PAGE = 0x200000;

    for (const auto& m : map_entries) {
        if (m.type == mem_type::reserved || m.type == mem_type::framebuffer || m.type == mem_type::mmio)
            continue;

        if (num_map != 0 && map[num_map - 1].first + map[num_map - 1].second == m.addr) {
            map[num_map - 1].second += m.len;
            continue;
        }

        if (num_map == map.size())
            return false;

        map[num_map].first = m.addr;
        map[num_map].second = m.len;
        num_map++;
    }

    for (size_t i = 0; i < num_map; i++) {
        auto& m = map[i];

        while (true) {
            if (m.first == (m.first & ~(GIGA_PAGE - 1)) && m.second >= GIGA_PAGE) {
                if (!map_physical_giga_page(m.first))
                    return false;

                if (m.second == GIGA_PAGE)
                    break;

                m.first += GIGA_PAGE;
                m.second -= GIGA_PAGE;
            } else if (m.first == (m.first & ~(HUGE_PAGE - 1)) && m.second >= HUGE_PAGE) {
                if (!map_physical_huge_page(m.first))
                    return false;

                if (m.second == HUGE_PAGE)
                    break;

                m.first += HUGE_PAGE;
                m.second -= HUGE_PAGE;
                continue;
            } else {
                if (!map_physical_page(m.first))
                    return false;

                if (m.second == PAGE_SIZE)
                    break;

                m.first += PAGE_SIZE;
                m.second -= PAGE_SIZE;
            }
        }
    }

    return true;
}

static bool load_initrd(void* data, uintptr_t size) {
    auto num_pages = bytes_to_pages(size);

    for (unsigned int i = 0; i < num_pages; i++) {
        auto pa = allocate_folio<true>(0, page_state::used);
        if (!pa)
            bsod("allocate_folio failed in load_initrd");

        if (!map_page<true>(pa, (uintptr_t)initrd_addr + (i << PAGE_SHIFT), mapping_type::read_write))
            bsod("map_page failed in load_initrd");
    }

    memcpy(initrd_addr, data, size);

    initrd = span(initrd_addr, size);

    // FIXME - should free this memory once boot is done

    return true;
}

#ifdef __x86_64__
static uint8_t get_maxphyaddr() {
    uint32_t eax, ebx, ecx, edx;

    __asm__ __volatile__ (
        "cpuid\n\t"
        : "=a" (eax), "=b" (ebx), "=c" (ecx), "=d" (edx)
        : "0" (0x80000000)
    );

    if (eax < 0x80000008) // memory cpuid not supported
        return 36;

    __asm__ __volatile__ (
        "cpuid\n\t"
        : "=a" (eax), "=b" (ebx), "=c" (ecx), "=d" (edx)
        : "0" (0x80000008)
    );

    return (uint8_t)(eax & 0xff);
}
#endif

template<bool no_lock>
void* malloc_aligned(size_t size, size_t align) {
    if (size == 0)
        return nullptr;

    void* ret;
    ::thread* t = nullptr;

    if constexpr (!no_lock) {
        t = get_current_thread();

        if (t)
            t->in_allocator++;
    }

    if (size < align)
        size = align;

    if (size <= 64)
        ret = alloc64.malloc<no_lock>();
    else if (size <= 128)
        ret = alloc128.malloc<no_lock>();
    else if (size <= 256)
        ret = alloc256.malloc<no_lock>();
    else if (size <= 512)
        ret = alloc512.malloc<no_lock>();
    else if (size <= 1024)
        ret = alloc1k.malloc<no_lock>();
    else if (size <= 2048)
        ret = alloc2k.malloc<no_lock>();
    else if (size <= 4096)
        ret = alloc4k.malloc<no_lock>();
    else if (size <= 8192)
        ret = alloc8k.malloc<no_lock>();
    else {
        bsod_format("malloc asked to do over-large allocation ({:x} bytes)\n", size);
        ret = nullptr;
    }

    if constexpr (!no_lock) {
        if (t)
            t->in_allocator--;

        if (!ret)
            print_allocator_failure_message();
    }

    return ret;
}

template void* malloc_aligned<true>(size_t size, size_t align);
template void* malloc_aligned<false>(size_t size, size_t align);

bool copy_map_ptr(const loader_block& lb) {
    auto map = span((map_entry*)lb.map_ptr, lb.num_map_entries);

    for (const auto& m : map) {
        auto e = (init_map_entry*)malloc_aligned<true>(sizeof(init_map_entry),
                                                       alignof(init_map_entry));
        if (!e)
            return false;

        e->addr = m.addr;
        e->len = m.len;
        e->type = m.type;
        insert_tail_list(init_mappings, e->le);
    }

    return true;
}

#ifdef __aarch64__
static void check_mair() {
    uint64_t mair;
    optional<uint8_t> normal, uncached, write_combine;

    __asm __volatile (
        "mrs %x[res], mair_el1"
        : [res] "=r" (mair)
    );

    for (uint8_t i = 0; i < 8; i++) {
        auto attr = (mair >> (i * 8)) & 0xff;

        if (attr == 0xff && !normal.has_value())
            normal = i;
        else if (attr == 0x00 && !uncached.has_value())
            uncached = i;
        else if (attr == 0x44 && !write_combine.has_value())
            write_combine = i;
    }

    if (!normal.has_value())
        bsod_format("could not find MAIR index for normal memory");

    if (!uncached.has_value())
        bsod_format("could not find MAIR index for uncached memory");

    // FIXME - surely we should be setting it in this case (though in which slot?)
    if (!write_combine.has_value())
        bsod_format("could not find MAIR index for write-combine memory");

    attr_index_normal = *normal;
    attr_index_uncached = *uncached;
    attr_index_write_combine = *write_combine;
}
#endif

bool init_memory(const loader_block& lb) {
    uint64_t num_memblock_bytes, num_memblock_pages, orig_scratch_pages, scratch_pages, needed_pages;
    unsigned int num_map_entries = lb.num_map_entries;
    uint64_t memblock_pa;
    auto lb_map = (map_entry*)lb.map_ptr;

    for (unsigned int i = 0; i < MAX_FOLIO_ORDER + 1; i++) {
        folio_free_lists[i].next = &folio_free_lists[i];
        folio_free_lists[i].prev = &folio_free_lists[i];
    }

#ifdef __aarch64__
    check_mair();

    {
        ARM64_CCSIDR_EL1 ccsidr;

        ccsidr.value = ccsidr_el1_load();

        cache_line_shift = ccsidr.LineSize + 4;
    }
#elifdef __x86_64__
    init_pat();

    MAXPHYADDR = get_maxphyaddr();
#endif

    // ignore any non-free entries at end of table
    while (num_map_entries > 0 && !treat_as_free(lb_map[num_map_entries - 1].type)) {
        num_map_entries--;
    }

    if (num_map_entries == 0)
        return false;

    auto map_entries = span(lb_map, num_map_entries);

    size_t first_real_entry = 0;
    for (size_t i = 0; i < num_map_entries; i++) {
        bool found = false;

        switch (map_entries[i].type) {
            case mem_type::free:
            case mem_type::initrd:
            case mem_type::paging_table:
            case mem_type::image:
            case mem_type::bootloader:
                first_real_entry = i;
                found = true;
                break;

            default:
                break;
        }

        if (found)
            break;
    }

    first_pfn = map_entries[first_real_entry].addr >> PAGE_SHIFT;

    auto& m = map_entries[num_map_entries - 1];
    total_pages = (m.addr + m.len) >> PAGE_SHIFT;

    bool use_huge_pages = false;

    if ((total_pages - first_pfn) * sizeof(page) >= 1 << HUGE_PAGE_SHIFT)
        use_huge_pages = true;

    num_memblock_bytes = total_pages * sizeof(page);
    num_memblock_pages = bytes_to_pages(num_memblock_bytes);

    if (use_huge_pages) {
        static const size_t PAGES_PER_HUGE_PAGE = 1 << (HUGE_PAGE_SHIFT - PAGE_SHIFT);

        // round up to next huge page size
        if (num_memblock_pages & (PAGES_PER_HUGE_PAGE - 1)) {
            num_memblock_pages &= ~(PAGES_PER_HUGE_PAGE - 1);
            num_memblock_pages += PAGES_PER_HUGE_PAGE;
        }

        if (first_pfn > 0)
            num_memblock_pages -= ((first_pfn * sizeof(page)) >> HUGE_PAGE_SHIFT) << (HUGE_PAGE_SHIFT - PAGE_SHIFT);
    } else {
        if (first_pfn > 0)
            num_memblock_pages -= (first_pfn * sizeof(page)) >> PAGE_SHIFT;
    }

    orig_scratch_pages = 5; // pages needed for paging tables

    // FIXME - don't hardcode as 512, should be PAGE_SIZE / pte size
    orig_scratch_pages += num_memblock_pages / 512; // for second-level pages
    orig_scratch_pages += num_memblock_pages / (512 * 512); // for third-level pages
    // FIXME - one less if huge pages?

    scratch_pages = orig_scratch_pages;
    needed_pages = num_memblock_pages + scratch_pages;

    // allocate physical pages for memblock

    memblock_pa = 0;
    for (auto& map : map_entries) {
        if (map.type == mem_type::free && map.len >= (needed_pages << PAGE_SHIFT)) {
            if (use_huge_pages) {
                auto start = map.addr;
                auto len = map.len;

                if (start & (HUGE_PAGE_SIZE - 1)) {
                    auto diff = HUGE_PAGE_SIZE - (start & (HUGE_PAGE_SIZE - 1));

                    if (len < diff)
                        continue;

                    start += diff;
                    len -= diff;
                }

                if (len >= (needed_pages << PAGE_SHIFT)) {
                    memblock_pa = start;
                    break;
                }
            } else {
                memblock_pa = map.addr;
                break;
            }
        }
    }

    if (memblock_pa == 0)
        return false;

    if (!map_memblock(memblock_pa, num_memblock_pages, scratch_pages, use_huge_pages))
        return false;

    // FIXME - do we need to flush the TLBs etc. on ARM here?

    // populate memblock from loader block

    for (size_t i = first_real_entry; i < num_map_entries; i++) {
        auto& map = map_entries[i];
        auto pfn_start = map.addr >> PAGE_SHIFT;

        switch (map.type) {
            case mem_type::free:
                for (uint64_t j = 0; j < map.len >> PAGE_SHIFT; j++) {
                    auto& p = pages[pfn_start + j];

                    insert_tail_list(folio_free_lists[0], p.free.le);
                    p.state = page_state::free;
                    p.order = 0;
                    free_folios[0]++;
                }

                num_ram_pages += map.len >> PAGE_SHIFT;
            break;

            case mem_type::initrd:
            case mem_type::paging_table:
            case mem_type::image:
                for (uint64_t j = 0; j < map.len >> PAGE_SHIFT; j++) {
                    auto& p = pages[pfn_start + j];

                    p.state = page_state::used;
                    p.order = 0;
                }

                num_ram_pages += map.len >> PAGE_SHIFT;
            break;

            case mem_type::bootloader:
                for (uint64_t j = 0; j < map.len >> PAGE_SHIFT; j++) {
                    auto& p = pages[pfn_start + j];

                    insert_tail_list(boot_pages, p.boot.le);
                    p.state = page_state::boot;
                    p.order = 0;
                }

                num_ram_pages += map.len >> PAGE_SHIFT;
            break;

            default:
                for (uint64_t j = 0; j < map.len >> PAGE_SHIFT; j++) {
                    auto& p = pages[pfn_start + j];

                    p.state = page_state::reserved;
                    p.order = 0;
                }
            break;
        }
    }

    // subtract memblock itself, and scratch that we've used
    mark_mem_as_used(memblock_pa, (num_memblock_pages + (orig_scratch_pages - scratch_pages)) << PAGE_SHIFT);

    // FIXME - page 0 and text console should be reserved rather than used

    if (first_real_entry == 0)
        mark_mem_as_used(0, PAGE_SIZE);

#ifdef __x86_64__
    if (lb.text_mode) {
        size_t bytes = lb.text_console.cols * lb.text_console.rows * sizeof(uint16_t);

        mark_mem_as_used(lb.text_console.phys_address,
                         bytes_to_pages(bytes) << PAGE_SHIFT);
    }
#endif

    // FIXME - MAX_PHYSICAL_MEMORY_BITS

    // FIXME - probably should double-check that framebuffer memory is marked used

    // FIXME - non-EFI bootloader should walk the ACPI tables and mark the memory
    //         as mem_type::acpi (Seabios E820 reports it as reserved)
    if (!map_physical_memory(map_entries)) {
        print("map_physical_memory failed\n");
        return false;
    }

    if (lb.initrd_size != 0) {
        load_initrd((void*)lb.initrd_data, lb.initrd_size);

        // FIXME - mark source memory as free (is page-aligned)
    }

    zero_pfn = allocate_folio<true>(0, page_state::used) >> PAGE_SHIFT;
    if (!zero_pfn) {
        print("could not allocate zero page\n");
        return false;
    }

    memset(phys_address(zero_pfn << PAGE_SHIFT), 0, PAGE_SIZE);

    return true;
}

extern "C"
void* malloc(size_t size) {
    return malloc_aligned(size, 1);
}

extern "C"
void* calloc(size_t nmemb, size_t size) {
    if (nmemb > SIZE_MAX / size)
        return nullptr;

    auto ptr = malloc(nmemb * size);
    if (!ptr)
        return nullptr;

    memset(ptr, 0, nmemb * size);

    return ptr;
}

extern "C"
void* realloc(void* ptr, size_t size) {
    if (!ptr)
        return malloc(size);
    else if (size == 0) {
        free(ptr);
        return nullptr;
    }

    if (!is_phys_memory(ptr))
        bsod_format("realloc called for non-physical address {:x}", (uintptr_t)ptr);

    size_t slab_size;

    switch (pages[phys_memory_pfn(ptr)].state) {
        case page_state::allocator_8k:
            slab_size = 8192;
            break;

        case page_state::allocator_4k:
            slab_size = 4096;
            break;

        case page_state::allocator_2k:
            slab_size = 2048;
            break;

        case page_state::allocator_1k:
            slab_size = 1024;
            break;

        case page_state::allocator_512:
            slab_size = 512;
            break;

        case page_state::allocator_256:
            slab_size = 256;
            break;

        case page_state::allocator_128:
            slab_size = 128;
            break;

        case page_state::allocator_64:
            slab_size = 64;
            break;

        default:
            bsod_format("realloc called for unexpected page state {}",
                        pages[phys_memory_pfn(ptr)].state);
    }

    if (size <= slab_size)
        return ptr;

    auto ret = malloc(size);
    if (!ret) {
        free(ptr);
        return nullptr;
    }

    memcpy(ret, ptr, slab_size);

    free(ptr);

    return ret;
}

template<bool no_lock>
static void free2(void* ptr) {
    if (!ptr)
        return;

    if (is_phys_memory(ptr)) {
        auto& page = pages[phys_memory_pfn(ptr)];

        switch (page.state) {
            case page_state::allocator_8k:
                alloc8k.free<no_lock>(ptr);
                return;

            case page_state::allocator_4k:
                alloc4k.free<no_lock>(ptr);
                return;

            case page_state::allocator_2k:
                alloc2k.free<no_lock>(ptr);
                return;

            case page_state::allocator_1k:
                alloc1k.free<no_lock>(ptr);
                return;

            case page_state::allocator_512:
                alloc512.free<no_lock>(ptr);
                return;

            case page_state::allocator_256:
                alloc256.free<no_lock>(ptr);
                return;

            case page_state::allocator_128:
                alloc128.free<no_lock>(ptr);
                return;

            case page_state::allocator_64:
                alloc64.free<no_lock>(ptr);
                return;

            default:
                bsod_format("free called for unexpected page state {}", page.state);
        }
    } else
        bsod_format("free called for non-physical address {:x}", (uintptr_t)ptr);
}

void free_no_lock(void* ptr) {
    free2<true>(ptr);
}

extern "C"
void free(void* ptr) {
    free2<false>(ptr);
}

extern "C++"
void* operator new(size_t count) {
    return malloc_aligned(count, 1);
}

extern "C++"
void* operator new(size_t count, align_val_t al) {
    return malloc_aligned(count, (size_t)al);
}

extern "C++"
void* operator new[](size_t count) {
    return malloc_aligned(count, 1);
}

extern "C++"
void operator delete(void* ptr) noexcept {
    free(ptr);
}

extern "C++"
void operator delete(void* ptr, size_t) noexcept {
    free(ptr);
}

extern "C++"
void operator delete(void* ptr, align_val_t) noexcept {
    free(ptr);
}

extern "C++"
void operator delete(void* ptr, size_t, align_val_t) noexcept {
    free(ptr);
}

extern "C++"
void operator delete[](void* ptr) noexcept {
    free(ptr);
}

extern "C++"
void operator delete[](void* ptr, size_t) noexcept {
    free(ptr);
}

static void try_to_compact(uint64_t pfn) {
    while (true) {
        uint64_t pfn_first, pfn_second;
        uint8_t order = pages[pfn].order;

        if (order == MAX_FOLIO_ORDER)
            return;

        auto num_pages = (uint64_t)1 << order;

        if (pfn & ((uint64_t)1 << order)) { // compact left
            if (pfn < first_pfn + num_pages)
                return;

            if (pages[pfn - num_pages].state != page_state::free)
                return;

            if (pages[pfn - num_pages].order != order)
                return;

            pfn_first = pfn - num_pages;
            pfn_second = pfn;
        } else { // compact right
            if (pfn + num_pages >= total_pages)
                return;

            if (pages[pfn + num_pages].state != page_state::free)
                return;

            if (pages[pfn + num_pages].order != order)
                return;

            pfn_first = pfn;
            pfn_second = pfn + num_pages;
        }

        remove_entry_list(pages[pfn_first].free.le);
        remove_entry_list(pages[pfn_second].free.le);

        free_folios[order] -= 2;

        for (uint64_t i = 0; i < num_pages * 2; i++) {
            pages[pfn_first + i].order++;
        }

        pages[pfn_second].state = page_state::folio_following;

        insert_tail_list(folio_free_lists[order + 1], pages[pfn_first].free.le);

        free_folios[order + 1]++;

        pfn = pfn_first;
    }
}

void free_folio_no_lock(uint64_t pa) {
    auto pfn = pa >> PAGE_SHIFT;

#ifdef DEBUG
    if (pfn < first_pfn)
        bsod_format("free_folio called for PFN {:x} below minimum {:x}", pfn, first_pfn);

    if (pages[pfn].state == page_state::free)
        bsod_format("free_folio called for PFN {:x} that is already free", pfn);

    if (pages[pfn].state == page_state::folio_following)
        bsod_format("free_folio called for PFN {:x} with state folio_following", pfn);
#endif

    if (page_state_is_refcounted(pages[pfn].state)) {
        pages[pfn].used.refcount--;

        if (pages[pfn].used.refcount != 0)
            return;
    }

#ifdef DEBUG
    if (pfn == zero_pfn)
        bsod("trying to free zero page");
#endif

    switch (pages[pfn].state) {
        using enum page_state;

        case allocator_8k:
        case allocator_4k:
        case allocator_2k:
        case allocator_1k:
        case allocator_512:
        case allocator_256:
        case allocator_128:
        case allocator_64:
            slab_pages_used -= 1 << pages[pfn].order;
            break;

        case cache:
            cache_pages_used -= 1 << pages[pfn].order;
            break;

        case used:
            used_pages -= 1 << pages[pfn].order;
            break;

        case pte:
            pte_pages_used -= 1 << pages[pfn].order;
            break;

        case process_memory:
            process_memory_pages_used -= 1 << pages[pfn].order;
            break;

        default:
            break;
    }

    insert_tail_list(folio_free_lists[pages[pfn].order], pages[pfn].free.le);
    pages[pfn].state = page_state::free;

    free_folios[pages[pfn].order]++;

    try_to_compact(pfn);
}

void free_folio(uint64_t pa) {
    lock_guard lock(pa_spinlock);

    free_folio_no_lock(pa);
}

void free_bootloader_memory() {
    while (!is_list_empty(boot_pages)) {
        auto& p = *(page*)((uint8_t*)boot_pages.next - offsetof(page, boot.le));
        auto orig_pfn = (uint64_t)(&p - pages);

        assert(p.state == page_state::boot);
        assert(p.order == 0);

        remove_entry_list(p.boot.le);

        free_folio_no_lock(orig_pfn << PAGE_SHIFT);
    }
}

uint64_t cow_folio(uint64_t pa, enum page_state state) {
    uint64_t pfn = pa >> PAGE_SHIFT;
    auto& p = pages[pfn];

    // FIXME - have a list of zeroed pages ready to go, and use these if COWing the zero page

    {
        lock_guard lock(pa_spinlock);

        assert(page_state_is_refcounted(p.state));

        if (p.used.refcount == 1) // no COW necessary
            return pa;
    }

    auto new_pa = allocate_folio(p.order, state);
    if (!new_pa)
        return 0;

    memcpy(phys_address(new_pa), phys_address(pa), PAGE_SIZE << p.order);

    bool beaten_to_it;

    {
        lock_guard lock(pa_spinlock);

        if (p.used.refcount == 1)
            beaten_to_it = true;
        else {
            beaten_to_it = false;
            p.used.refcount--;
        }
    }

    if (beaten_to_it) {
        free_folio(new_pa);
        return pa;
    }

    return new_pa;
}

#ifdef __aarch64__
void unmap_page(uint64_t va) {
    auto ttbr1 = ttbr1_el1_load();
    auto& level1 = *(ARM64_HARDWARE_PTE*)phys_address(ttbr1 | (((va & 0xff8000000000) >> 39) << 3));
    auto& level2 = *(ARM64_HARDWARE_PTE*)phys_address((level1.pfn << PAGE_SHIFT) | (((va & 0x7fc0000000) >> 30) << 3));
    auto& level3 = *(ARM64_HARDWARE_PTE*)phys_address((level2.pfn << PAGE_SHIFT) | (((va & 0x3fe00000) >> 21) << 3));
    auto& pt_entry = *(ARM64_HARDWARE_PTE*)phys_address((level3.pfn << PAGE_SHIFT) | (((va & 0x1ff000) >> PAGE_SHIFT) << 3));

    pt_entry.valid = 0;

    __asm __volatile (
        "dsb ishst\n"
        "tlbi vae1is, %x[res]\n"
        "dsb ish\n"
        "isb\n"
        :
        : [res] "r" ((va >> PAGE_SHIFT) & 0xfffffffffff)
        : "memory"
    );
}
#elifdef __x86_64__
void unmap_page(uint64_t va) {
    auto& level1 = *(HARDWARE_PTE*)phys_address((__readcr3() & 0xfffffffffffff000) | (((va & 0xff8000000000) >> 39) << 3));
    auto& level2 = *(HARDWARE_PTE*)phys_address((level1.pfn << PAGE_SHIFT) | (((va & 0x7fc0000000) >> 30) << 3));
    auto& level3 = *(HARDWARE_PTE*)phys_address((level2.pfn << PAGE_SHIFT) | (((va & 0x3fe00000) >> 21) << 3));
    auto& pt_entry = *(HARDWARE_PTE*)phys_address((level3.pfn << PAGE_SHIFT) | (((va & 0x1ff000) >> PAGE_SHIFT) << 3));

    pt_entry.p = 0;

    __asm __volatile(
        "invlpg %0"
        :
        : "m" (va)
    );
}
#endif

#ifdef __aarch64__
ARM64_HARDWARE_PTE* find_pte(uint64_t va) {
    bool lower_half = !(va & 0x8000000000000000);

    auto pte0 = span((ARM64_HARDWARE_PTE*)phys_address(lower_half ? ttbr0_el1_load() : ttbr1_el1_load()),
                     PAGE_SIZE / sizeof(ARM64_HARDWARE_PTE));
    auto& p0 = pte0[(va & 0xff8000000000) >> 39];

    if (!p0.valid)
        return nullptr;

    auto pte1 = span((ARM64_HARDWARE_PTE*)phys_address(p0.pfn << PAGE_SHIFT),
                     PAGE_SIZE / sizeof(ARM64_HARDWARE_PTE));
    auto& p1 = pte1[(va & 0x7fc0000000) >> 30];

    if (!p1.valid)
        return nullptr;

    if (!p1.table_entry)
        return &p1;

    auto pte2 = span((ARM64_HARDWARE_PTE*)phys_address(p1.pfn << PAGE_SHIFT),
                     PAGE_SIZE / sizeof(ARM64_HARDWARE_PTE));
    auto& p2 = pte2[(va & 0x3fe00000) >> 21];

    if (!p2.valid)
        return nullptr;

    if (!p2.table_entry)
        return &p2;

    auto pte3 = span((ARM64_HARDWARE_PTE*)phys_address(p2.pfn << PAGE_SHIFT),
                     PAGE_SIZE / sizeof(ARM64_HARDWARE_PTE));

    return &pte3[(va & 0x1ff000) >> PAGE_SHIFT];
}

void protect_page(uint64_t va, enum mapping_type type) {
    // FIXME - can we do this without calling ttbr1_el1_load every time?

    auto& pte = *find_pte(va);

    pte.UXN = 1;

    switch (type) {
        case mapping_type::read_write:
            pte.AP = ARM64_PTE_AP_EL1RW;
            pte.PXN = 1;
        break;

        case mapping_type::read_only:
            pte.AP = ARM64_PTE_AP_EL1RO;
            pte.PXN = 1;
        break;

        case mapping_type::read_execute:
            pte.AP = ARM64_PTE_AP_EL1RO;
            pte.PXN = 0;
        break;

        case mapping_type::read_write_execute:
            pte.AP = ARM64_PTE_AP_EL1RW;
            pte.PXN = 0;
        break;

        case mapping_type::no_cache:
        case mapping_type::no_access:
        case mapping_type::write_combine:
        case mapping_type::reserved:
            break;
    }
}
#elifdef __x86_64__
static void protect_page2(volatile HARDWARE_PTE& pt_entry, enum mapping_type type, bool ks) {
    lock_guard lock(protect_page_spinlock);

    // FIXME - do we really need the spinlock?

    switch (type) {
        case mapping_type::read_write:
            pt_entry.xd = 1;
            pt_entry.w = 1;
            pt_entry.ps = 0;
            pt_entry.pcd = 0;
            pt_entry.pwt = 0;
        break;

        case mapping_type::read_only:
            pt_entry.xd = 1;
            pt_entry.w = 0;
            pt_entry.ps = 0;
            pt_entry.pcd = 0;
            pt_entry.pwt = 0;
        break;

        case mapping_type::no_access:
        case mapping_type::read_execute:
            pt_entry.xd = 0;
            pt_entry.w = 0;
            pt_entry.ps = 0;
            pt_entry.pcd = 0;
            pt_entry.pwt = 0;
        break;

        case mapping_type::read_write_execute:
            pt_entry.xd = 0;
            pt_entry.w = 1;
            pt_entry.ps = 0;
            pt_entry.pcd = 0;
            pt_entry.pwt = 0;
        break;

        case mapping_type::no_cache:
            pt_entry.xd = 1;
            pt_entry.w = 1;
            pt_entry.ps = 0;
            pt_entry.pcd = 1;
            pt_entry.pwt = 0;
        break;

        case mapping_type::write_combine:
            pt_entry.xd = 1;
            pt_entry.w = 1;
            pt_entry.ps = 1;
            pt_entry.pcd = 1;
            pt_entry.pwt = 0;
        break;

        case mapping_type::reserved:
        break;
    }

    pt_entry.u = (type == mapping_type::no_access || ks) ? 0 : 1;
}

void protect_page(uint64_t va, enum mapping_type type) {
    volatile auto& pt_entry = *(HARDWARE_PTE*)(SELFMAP | (((va & 0xfffffffff000) >> PAGE_SHIFT) << 3));

    protect_page2(pt_entry, type, va & 0x8000000000000000);
}
#endif

void mark_vamem_as_used(uint64_t off, size_t num_pages) {
    if (off & 63) {
        auto& b = vablock[off >> 6];

        while (off & 63 && num_pages != 0) {
            b &= ~((uint64_t)1 << (63 - (off & 63)));
            off++;
            num_pages--;
        }
    }

    if (num_pages == 0)
        return;

    memset(vablock + (off >> 6), 0, (num_pages >> 6) * sizeof(uint64_t));

    if (num_pages & 63) {
        off += num_pages & (uint64_t)~63;
        num_pages &= 63;

        auto& b = vablock[off >> 6];

        while (num_pages != 0) {
            b &= ~((uint64_t)1 << (63 - (off & 63)));
            off++;
            num_pages--;
        }
    }
}

bool init_vablock() {
    vablock_size = bytes_to_pages((total_pages + 7) / 8) * 2 << PAGE_SHIFT;

    // VA block reserved is 64 GB, don't go over this
    if (vablock_size > 0x200000)
        vablock_size = 0x200000;

    auto num_pages = vablock_size >> PAGE_SHIFT;
    auto va = (uintptr_t)vablock;

    for (unsigned int i = 0; i < num_pages; i++) {
        auto pa = allocate_folio<true>(0, page_state::used);
        if (!pa)
            return false;

#ifdef __aarch64__
        if (!map_page<true>(pa, va, mapping_type::read_write)) {
            print("map_page failed\n");
            return false;
        }
#elifdef __x86_64__
        if (!map_page(pa, va, mapping_type::read_write)) {
            print("map_page failed\n");
            return false;
        }
#endif

        va += PAGE_SIZE;
    }

    // 0 = used, 1 = free
    memset(vablock, 0xff, vablock_size);

    mark_vamem_as_used(0, num_pages);

    return true;
}

static inline __attribute((always_inline)) uint64_t allocate_va_no_lock(uint32_t num_pages) {
    auto mb = span((uint64_t*)vablock, vablock_size / sizeof(uint64_t));
    uint64_t run_start = 0;
    uint64_t run_length = 0;
    uint64_t mask = 0;

    if (num_pages < 64)
        mask = (((uint64_t)1 << num_pages) - 1) << (uint64_t)(64 - num_pages);

    // start from where we left off last time, to reduce TLB caching issues
    static uint64_t last_i = 0, last_j = 0;

    bool wrapped = false;

    while (true) {
        for (uint64_t i = last_i; i < mb.size(); i++) {
            if (mb[i] & 0x8000000000000000 && last_j == 0) {
                if (run_length == 0)
                    run_start = i * 64;

                run_length += (uint64_t)countl_one(mb[i]);

                if (run_length >= num_pages) {
                    mark_vamem_as_used(run_start, num_pages);

                    uint64_t run_end = run_start + num_pages;

                    last_i = run_end / 64;
                    last_j = run_end % 64;

                    return (uintptr_t)vablock + (run_start << PAGE_SHIFT);
                }
            } else
                run_length = 0;

            if (num_pages < 64) {
                auto m = mask;
                for (uint64_t j = 0; j < 64 - num_pages; j++) {
                    if (j >= last_j && (mb[i] & m) == m) {
                        mb[i] &= ~m;
                        last_i = i;
                        last_j = j + num_pages;
                        return (uintptr_t)vablock + (((i * 64) + j) << PAGE_SHIFT);
                    }

                    m >>= 1;
                }
            }

            auto val = mb[i];

            if (i == last_i && last_j != 0) { // clear first last_j bits
                auto mask = (uint64_t)1 << last_j;

                mask--;
                mask <<= 64 - last_j;
                val &= ~mask;
            }

            last_j = 0;

            if (val == 0xffffffffffffffff)
                continue;

            auto t1 = (uint64_t)countr_one(val);
            run_length = t1;
            run_start = ((i + 1) * 64) - t1;
        }

        if (run_length >= num_pages) {
            mark_vamem_as_used(run_start, num_pages);

            uint64_t run_end = run_start + num_pages;

            last_i = run_end / 64;
            last_j = run_end % 64;

            return (uintptr_t)vablock + (run_start << PAGE_SHIFT);
        }

        // FIXME - issue IPIs to clear TLBs on other CPUs before reusing freed VA space

        if (!wrapped && (last_i != 0 || last_j != 0)) {
            wrapped = true;
            last_i = 0;
            last_j = 0;
            run_start = 0;
            run_length = 0;
            continue;
        }

        return 0;
    }
}

template<bool no_lock>
uint64_t allocate_va(uint32_t num_pages) {
    if constexpr (no_lock)
        return allocate_va_no_lock(num_pages);
    else {
        lock_guard lock(va_spinlock);

        return allocate_va_no_lock(num_pages);
    }
}

template uint64_t allocate_va<true>(uint32_t);
template uint64_t allocate_va<false>(uint32_t);

void free_va(uint64_t va, uint32_t num_pages) {
    va -= (uintptr_t)vablock;
    va >>= PAGE_SHIFT;

    lock_guard lock(va_spinlock);

    auto mb = span((uint64_t*)vablock, vablock_size / sizeof(uint64_t));

    for (unsigned int n = 0; n < num_pages; n++) {
        uint64_t i = va / 64;
        uint64_t j = 63 - (va % 64);

        mb[i] |= (uint64_t)1 << j;

        va++;
    }
}

#ifdef __aarch64__
uint64_t va_to_pa_lookup(uint64_t va) {
    // FIXME - huge pages

    auto ttbr1 = ttbr1_el1_load();
    auto& level1 = *(ARM64_HARDWARE_PTE*)phys_address(ttbr1 | (((va & 0xff8000000000) >> 39) << 3));
    auto& level2 = *(ARM64_HARDWARE_PTE*)phys_address((level1.pfn << PAGE_SHIFT) | (((va & 0x7fc0000000) >> 30) << 3));
    auto& level3 = *(ARM64_HARDWARE_PTE*)phys_address((level2.pfn << PAGE_SHIFT) | (((va & 0x3fe00000) >> 21) << 3));
    auto& pt_entry = *(ARM64_HARDWARE_PTE*)phys_address((level3.pfn << PAGE_SHIFT) | (((va & 0x1ff000) >> PAGE_SHIFT) << 3));

    return (uint64_t)pt_entry.pfn << PAGE_SHIFT;
}
#elifdef __x86_64__
uint64_t va_to_pa_lookup(uint64_t va) {
    // FIXME - huge pages

    auto& level1 = *(HARDWARE_PTE*)phys_address((__readcr3() & 0xfffffffffffff000) | (((va & 0xff8000000000) >> 39) << 3));
    auto& level2 = *(HARDWARE_PTE*)phys_address((level1.pfn << PAGE_SHIFT) | (((va & 0x7fc0000000) >> 30) << 3));
    auto& level3 = *(HARDWARE_PTE*)phys_address((level2.pfn << PAGE_SHIFT) | (((va & 0x3fe00000) >> 21) << 3));
    auto& pt_entry = *(HARDWARE_PTE*)phys_address((level3.pfn << PAGE_SHIFT) | (((va & 0x1ff000) >> PAGE_SHIFT) << 3));

    return (uint64_t)pt_entry.pfn << PAGE_SHIFT;
}
#endif

uint8_t get_folio_order(uint64_t pa) {
    return pages[pa >> PAGE_SHIFT].order;
}

template<bool no_lock>
bool map_folio(uint64_t pa, uint64_t va, enum mapping_type type) {
    auto order = get_folio_order(pa);

    // FIXME - huge pages

    for (unsigned int i = 0; i < (unsigned int)(1 << order); i++) {
        if (!map_page<no_lock>(pa + (i << PAGE_SHIFT), va + (i << PAGE_SHIFT), type)) {
            for (unsigned int j = 0; j < i; j++) {
                unmap_page(va + (j << PAGE_SHIFT));
            }

            return false;
        }
    }

    return true;
}

template bool map_folio<true>(uint64_t pa, uint64_t va, enum mapping_type type);
template bool map_folio<false>(uint64_t pa, uint64_t va, enum mapping_type type);

template<unsigned N, enum page_state S>
template<bool no_lock>
void* allocator_folio<N, S>::malloc() {
    auto p = allocate_folio<no_lock>(N, S);
    if (!p)
        return nullptr;

    return phys_address(p);
}

template<unsigned N, enum page_state S>
template<bool no_lock>
void allocator_folio<N, S>::free(void* ptr) {
    auto pfn = phys_memory_pfn(ptr);

    if constexpr (no_lock)
        free_folio_no_lock(pfn << PAGE_SHIFT);
    else
        free_folio(pfn << PAGE_SHIFT);
}

template<unsigned N, unsigned P, enum page_state S>
template<bool no_lock>
uint64_t allocator_cb<N, P, S>::malloc_pa() {
    static constexpr unsigned int BITMAP_BITS_PER_PAGE = sizeof(uint64_t) * 8 / PAGES_PER_BITMAP_BLOCK;
    static constexpr size_t GRANULARITY = PAGE_SIZE / BITMAP_BITS_PER_PAGE;
    static constexpr uint64_t MASK = BITMAP_BITS_PER_PAGE == 64 ? 0xffffffffffffffff : ((uint64_t)1 << BITMAP_BITS_PER_PAGE) - 1;

    for (unsigned int i = 0; i < NUM_PAGES / PAGES_PER_BITMAP_BLOCK; i++) {
        unsigned int bit;

        if (bitmap[i] == 0xffffffffffffffff || bitmap[i] == 0)
            continue;

        auto b2 = bitmap[i];
        bool found = false;

        bit = 0;

        for (unsigned j = 0; j < PAGES_PER_BITMAP_BLOCK; j++) {
            if ((b2 & MASK) != MASK && (b2 & MASK) != 0) {
                for (unsigned int k = 0; k < BITMAP_BITS_PER_PAGE; k++) {
                    if (!(b2 & 0x1)) {
                        found = true;
                        break;
                    }

                    bit++;
                    b2 >>= 1;
                }

                if (found)
                    break;
            } else {
                if constexpr (BITMAP_BITS_PER_PAGE < 64)
                    b2 >>= BITMAP_BITS_PER_PAGE;

                bit += BITMAP_BITS_PER_PAGE;
            }
        }

        if (!found)
            continue;

        assert(!(bitmap[i] & ((uint64_t)1 << bit)));
        bitmap[i] |= (uint64_t)1 << bit;

        unsigned int index = (i * PAGES_PER_BITMAP_BLOCK) + PAGES_PER_BITMAP_BLOCK - 1;

        for (unsigned int j = 0; j < PAGES_PER_BITMAP_BLOCK; j++) {
            if (bit < BITMAP_BITS_PER_PAGE) {
                uint64_t addr = (pfns[index] << PAGE_SHIFT) + ((BITMAP_BITS_PER_PAGE - 1) * GRANULARITY);

                for (unsigned int k = 0; k < BITMAP_BITS_PER_PAGE; k++) {
                    if (bit == 0)
                        return addr;

                    bit--;
                    addr -= GRANULARITY;
                }
            } else {
                index--;
                bit -= BITMAP_BITS_PER_PAGE;
            }
        }
    }

    auto pfn = allocate_folio<no_lock>(0, page_state_type) >> PAGE_SHIFT;
    if (!pfn)
        return 0;

    auto& p = pages[pfn];

    p.allocator.cb = this;

    bool found = false;

    for (unsigned int i = 0; i < NUM_PAGES / PAGES_PER_BITMAP_BLOCK; i++) {
        unsigned int bit;

        if (bitmap[i] == 0xffffffffffffffff)
            continue;

        auto b2 = bitmap[i];

        for (unsigned int j = 0; j < PAGES_PER_BITMAP_BLOCK; j++) {
            if (!(b2 & MASK)) {
                bit = (j * BITMAP_BITS_PER_PAGE) + BITMAP_BITS_PER_PAGE - 1;
                p.allocator.index = (i * PAGES_PER_BITMAP_BLOCK) + PAGES_PER_BITMAP_BLOCK - 1 - j;
                found = true;
                break;
            }

            if constexpr (BITMAP_BITS_PER_PAGE < 64)
                b2 >>= BITMAP_BITS_PER_PAGE;
        }

        if (!found)
            continue;

        assert(!(bitmap[i] & (uint64_t)1 << bit));

        bitmap[i] |= (uint64_t)1 << bit;
        pfns[p.allocator.index] = pfn;

        return pfn << PAGE_SHIFT;
    }

    free_folio(pfn << PAGE_SHIFT);

    full = true;

    return 0;
}

template<unsigned N, unsigned P, enum page_state S>
template<bool no_lock>
void allocator_cb<N, P, S>::free(uint64_t index, ::allocator<N, P, S>& alloc) {
    auto& b = bitmap[index / 64];
    unsigned int bit = 63 - (index & 63);

    assert(b & ((uint64_t)1 << bit));

    b &= ~((uint64_t)1 << bit);

    static constexpr unsigned int BITMAP_BITS_PER_PAGE = sizeof(uint64_t) * 8 / PAGES_PER_BITMAP_BLOCK;
    static constexpr uint64_t MASK = BITMAP_BITS_PER_PAGE == 64 ? 0xffffffffffffffff : ((uint64_t)1 << BITMAP_BITS_PER_PAGE) - 1;

    auto b2 = b;

    if (full) {
        full = false;
        remove_entry_list(le);
        insert_tail_list(alloc.control_blocks, le);
    }

    for (unsigned int i = 0; i < sizeof(uint64_t) * 8 / BITMAP_BITS_PER_PAGE; i++) {
        if ((bit < BITMAP_BITS_PER_PAGE) && b2 & MASK)
            return;

        bit -= BITMAP_BITS_PER_PAGE;

        if constexpr (BITMAP_BITS_PER_PAGE < 64)
            b2 >>= BITMAP_BITS_PER_PAGE;
    }

    if constexpr (no_lock)
        free_folio_no_lock(pfns[index / BITMAP_BITS_PER_PAGE] << PAGE_SHIFT);
    else
        free_folio(pfns[index / BITMAP_BITS_PER_PAGE] << PAGE_SHIFT);

#ifdef DEBUG
    pfns[index / BITMAP_BITS_PER_PAGE] = 0;
#endif
}

template<unsigned N, unsigned P, enum page_state S>
template<bool no_lock>
void* ::allocator<N, P, S>::malloc() {
    // FIXME - move calls to allocate_page out of this object's spinlock

    auto func = [&]() -> void* {
        for (auto le = control_blocks.next; le != &control_blocks; le = le->next) {
            auto& cb = containing_record<cb_type>(le);

            auto pa = cb.template malloc_pa<no_lock>();
            if (!pa) {
                if (cb.full) {
                    le = le->prev;
                    remove_entry_list(cb.le);
                    insert_tail_list(full_blocks, cb.le);
                }

                continue;
            }

            return phys_address(pa);
        }

        auto p = allocate_folio<no_lock>(0, page_state::used);
        if (!p)
            return nullptr;

        auto cb = (cb_type*)phys_address(p);

        new (cb) cb_type;

        insert_tail_list(control_blocks, cb->le);

        auto pa = cb->template malloc_pa<no_lock>();
        if (!pa)
            return nullptr;

        return phys_address(pa);
    };

    if constexpr (no_lock)
        return func();
    else {
        lock_guard l(lock);
        return func();
    }
}

template<unsigned N, unsigned P, enum page_state S>
template<bool no_lock>
void ::allocator<N, P, S>::free(void* ptr) {
    auto pfn = phys_memory_pfn(ptr);
    auto& p = pages[pfn];

    auto& cb = *(cb_type*)p.allocator.cb;

    auto off = (uintptr_t)ptr & (PAGE_SIZE - 1);

    static constexpr size_t GRANULARITY = PAGE_SIZE * cb_type::PAGES_PER_BITMAP_BLOCK / (8 * sizeof(uint64_t));

    assert(!(off & (GRANULARITY - 1)));
    assert(cb.pfns[p.allocator.index] == pfn);

    uint64_t index = p.allocator.index * 8 * sizeof(uint64_t) / cb_type::PAGES_PER_BITMAP_BLOCK;

    while (off > 0) {
        off -= GRANULARITY;
        index++;
    }

    if constexpr (no_lock)
        cb.template free<true>(index, *this);
    else {
        lock_guard l(lock);
        cb.template free<false>(index, *this);
    }
}

static constexpr uint8_t pages_to_max_folio_order(size_t p) {
    return min((uint8_t)((8 * sizeof(p)) - (uint8_t)countl_zero(p) - 1), MAX_FOLIO_ORDER);
}

template<bool no_lock = false>
uint64_t try_allocate_folio(uint8_t order, enum page_state state = page_state::used) {
    auto func = [&]() -> uint64_t {
        while (true) {
            if (is_list_empty(folio_free_lists[order])) {
                if (order == 0)
                    break;

                order--;
                continue;
            }

            auto& p = *(page*)((uint8_t*)folio_free_lists[order].next - offsetof(page, free.le));
            auto pfn = (uint64_t)(&p - pages);

            remove_entry_list(p.free.le);
            p.state = state;

            if (page_state_is_refcounted(state))
                p.used.refcount = 1;

            free_folios[order]--;

            return pfn << PAGE_SHIFT;
        }

        // if couldn't allocate anything, try to allocate a level-0 folio through fragmentation

        return allocate_folio<true>(0, state);
    };

    if constexpr (no_lock)
        return func();
    else {
        lock_guard lock(pa_spinlock);
        return func();
    }
}

void* vmalloc(size_t size) {
    uint64_t num_pages = bytes_to_pages(size);
    uint64_t pages_left = num_pages;

    // FIXME - map with huge pages if possible

    if (size == 0)
        return nullptr;

    auto orig_va = allocate_va((uint32_t)num_pages);
    if (!orig_va) {
        print("allocate_va failed\n");
        return nullptr;
    }

    auto va = orig_va;

    while (pages_left > 0) {
        // auto max_order = pages_to_max_folio_order(pages_left); // FIXME
        uint8_t max_order = 0;

        auto pa = try_allocate_folio(max_order);
        if (!pa) {
            print("try_allocate_folio failed\n");

            va = orig_va;
            while (pages_left < num_pages) {
                auto pa = va_to_pa_lookup(va);
                auto order = get_folio_order(pa);

                free_folio(pa);

                for (unsigned int i = 0; i < (unsigned int)(1 << order); i++) {
                    unmap_page(va);
                    va += PAGE_SIZE;
                }

                pages_left += 1 << order;
            }

            free_va(orig_va, (uint32_t)num_pages);

            return nullptr;
        }

        auto order = get_folio_order(pa);

        if (!map_folio(pa, va, mapping_type::read_write)) {
            free_folio(pa);

            va = orig_va;
            while (pages_left < num_pages) {
                auto pa = va_to_pa_lookup(va);
                auto order = get_folio_order(pa);

                free_folio(pa);

                for (unsigned int i = 0; i < (unsigned int)(1 << order); i++) {
                    unmap_page(va);
                    va += PAGE_SIZE;
                }

                pages_left += 1 << order;
            }

            free_va(orig_va, (uint32_t)num_pages);

            return nullptr;
        }

        va += 1 << (order + PAGE_SHIFT);
        pages_left -= 1 << order;
    }

    return (void*)orig_va;
}

void vfree(void* ptr, size_t size) {
    uint64_t num_pages = bytes_to_pages(size);
    uint64_t pages_left = num_pages;
    auto va = (uintptr_t)ptr;

    while (pages_left > 0) {
        auto pa = va_to_pa_lookup(va);
        auto order = get_folio_order(pa);

        free_folio(pa);

        for (unsigned int i = 0; i < (unsigned int)(1 << order); i++) {
            unmap_page(va);
            va += PAGE_SIZE;
        }

        pages_left -= 1 << order;
    }

    free_va((uintptr_t)ptr, (uint32_t)num_pages);
}

void increase_page_refcount(uint64_t pfn) {
    auto& p = pages[pfn];

    // FIXME - can we avoid global spinlock?

    {
        lock_guard lock(pa_spinlock);

        assert(page_state_is_refcounted(p.state));

        p.used.refcount++;
    }
}

template<bool no_lock>
void* allocate_stack() {
    auto va = allocate_va<no_lock>(KERNEL_STACK_PAGES + KERNEL_GUARD_PAGES);
    if (!va) {
        print("allocate_va failed\n");
        return nullptr;
    }

    auto orig_va = va;
    uint64_t pages_left = KERNEL_STACK_PAGES;

    va += KERNEL_GUARD_PAGES << PAGE_SHIFT;

    while (pages_left > 0) {
        auto max_order = pages_to_max_folio_order(pages_left);

        auto pa = try_allocate_folio<no_lock>(max_order);
        if (!pa) {
            va = orig_va + (KERNEL_GUARD_PAGES << PAGE_SHIFT);
            while (pages_left < KERNEL_STACK_PAGES) {
                auto pa = va_to_pa_lookup(va);
                auto order = get_folio_order(pa);

                free_folio(pa);

                for (unsigned int i = 0; i < (unsigned int)(1 << order); i++) {
                    unmap_page(va);
                    va += PAGE_SIZE;
                }

                pages_left += 1 << order;
            }

            free_va(orig_va, KERNEL_STACK_PAGES + KERNEL_GUARD_PAGES);

            return nullptr;
        }

        auto order = get_folio_order(pa);

        if (!map_folio<no_lock>(pa, va, mapping_type::read_write)) {
            print("map_page failed\n");

            free_folio(pa);

            va = orig_va + (KERNEL_GUARD_PAGES << PAGE_SHIFT);
            while (pages_left < KERNEL_STACK_PAGES) {
                auto pa = va_to_pa_lookup(va);
                auto order = get_folio_order(pa);

                free_folio(pa);

                for (unsigned int i = 0; i < (unsigned int)(1 << order); i++) {
                    unmap_page(va);
                    va += PAGE_SIZE;
                }

                pages_left += 1 << order;
            }

            free_va(orig_va, KERNEL_STACK_PAGES + KERNEL_GUARD_PAGES);

            return nullptr;
        }

        va += 1 << (order + PAGE_SHIFT);
        pages_left -= 1 << order;
    }

    return (void*)orig_va;
}

template void* allocate_stack<true>();
template void* allocate_stack<false>();

enum mapping_type characteristics_to_mapping_type(uint32_t c) {
    if (c & IMAGE_SCN_MEM_WRITE && !(c & IMAGE_SCN_MEM_EXECUTE))
        return mapping_type::read_write;
    else if (c & IMAGE_SCN_MEM_WRITE && c & IMAGE_SCN_MEM_EXECUTE)
        return mapping_type::read_write_execute;
    else if (!(c & IMAGE_SCN_MEM_WRITE) && !(c & IMAGE_SCN_MEM_EXECUTE))
        return mapping_type::read_only;
    else if (!(c & IMAGE_SCN_MEM_WRITE) && c & IMAGE_SCN_MEM_EXECUTE)
        return mapping_type::read_execute;

    return mapping_type::read_only;
}

void protect_kernel_pages() {
    const auto& dos_header = *(IMAGE_DOS_HEADER*)__image_base__;

    if (dos_header.e_magic != IMAGE_DOS_SIGNATURE) {
        print("Incorrect DOS signature.\n");
        return;
    }

    const auto& nt_header = *(IMAGE_NT_HEADERS*)(__image_base__ + dos_header.e_lfanew);

    if (nt_header.Signature != IMAGE_NT_SIGNATURE) {
        print("Incorrect PE signature.\n");
        return;
    }

    span<const IMAGE_SECTION_HEADER> sections;

    if (nt_header.OptionalHeader32.Magic == IMAGE_NT_OPTIONAL_HDR64_MAGIC)
        sections = span((IMAGE_SECTION_HEADER*)((uint8_t*)&nt_header.OptionalHeader64 + nt_header.FileHeader.SizeOfOptionalHeader), nt_header.FileHeader.NumberOfSections);
    else if (nt_header.OptionalHeader32.Magic == IMAGE_NT_OPTIONAL_HDR32_MAGIC)
        sections = span((IMAGE_SECTION_HEADER*)((uint8_t*)&nt_header.OptionalHeader32 + nt_header.FileHeader.SizeOfOptionalHeader), nt_header.FileHeader.NumberOfSections);
    else {
        print("Unrecognized optional header signature.\n");
        return;
    }

    // first page
    protect_page((uintptr_t)__image_base__, mapping_type::read_only);

    for (const auto& sect : sections) {
        if (sect.VirtualSize == 0)
            continue;

        auto pages = bytes_to_pages(sect.VirtualSize);
        auto va = (uintptr_t)__image_base__ + sect.VirtualAddress;

        for (unsigned int i = 0; i < pages; i++) {
            protect_page(va, characteristics_to_mapping_type(sect.Characteristics));
            va += PAGE_SIZE;
        }
    }
}
