// SPDX-License-Identifier: GPL-2.0-only
module;

#include <atomic>
#include <span>
#include <string_view>
#include <mutex>
#include <memory>

export module objects;

import nt;
import list;
import format;

using namespace std;

export enum class object_type {
    thread,
    timer,
    event,
    chardev,
    semaphore,
    volume,
    inode,
    process,
    section,
    file,
    socket,
    fifo,
    token,
};

template<>
consteval bool format_spec_valid<object_type>(string_view fmt) {
    return fmt.empty();
}

export span<char> do_format_arg(span<char> sp, string_view, object_type arg) {
    switch (arg) {
        using enum object_type;

        case thread:
            return do_format_arg(sp, "", "thread");
        case timer:
            return do_format_arg(sp, "", "timer");
        case event:
            return do_format_arg(sp, "", "event");
        case chardev:
            return do_format_arg(sp, "", "chardev");
        case semaphore:
            return do_format_arg(sp, "", "semaphore");
        case volume:
            return do_format_arg(sp, "", "volume");
        case inode:
            return do_format_arg(sp, "", "inode");
        case process:
            return do_format_arg(sp, "", "process");
        case section:
            return do_format_arg(sp, "", "section");
        case file:
            return do_format_arg(sp, "", "file");
        case socket:
            return do_format_arg(sp, "", "socket");
        case fifo:
            return do_format_arg(sp, "", "fifo");
        case token:
            return do_format_arg(sp, "", "token");
        default:
            return do_format_arg(sp, "", (unsigned int)arg);
    }
}

export
template<typename T>
concept object_can_have_handle = is_same_v<remove_cvref_t<decltype(T::generic_read)>, ACCESS_MASK> &&
    is_same_v<remove_cvref_t<decltype(T::generic_write)>, ACCESS_MASK> &&
    is_same_v<remove_cvref_t<decltype(T::generic_execute)>, ACCESS_MASK> &&
    is_same_v<remove_cvref_t<decltype(T::generic_all)>, ACCESS_MASK> &&
    is_same_v<remove_cvref_t<decltype(T::valid_access_mask)>, ACCESS_MASK> &&
    requires(T t) {
        { t.get_maximum_access_mask() } -> same_as<ACCESS_MASK>;
    };

export
template<object_can_have_handle T>
nt_status resolve_access_mask(ACCESS_MASK& access_mask) {
    if (access_mask & GENERIC_READ) {
        access_mask &= ~GENERIC_READ;
        access_mask |= T::generic_read;
    }

    if (access_mask & GENERIC_WRITE) {
        access_mask &= ~GENERIC_WRITE;
        access_mask |= T::generic_write;
    }

    if (access_mask & GENERIC_EXECUTE) {
        access_mask &= ~GENERIC_EXECUTE;
        access_mask |= T::generic_execute;
    }

    if (access_mask & GENERIC_ALL) {
        access_mask &= ~GENERIC_ALL;
        access_mask |= T::generic_all;
    }

    if (access_mask & MAXIMUM_ALLOWED) {
        access_mask &= ~MAXIMUM_ALLOWED;
        access_mask |= T::generic_all;
        // FIXME - should also include ACCESS_SYSTEM_SECURITY if token allows it
    }

    if (access_mask & ~T::valid_access_mask)
        return nt_status::ACCESS_DENIED;

    return nt_status::SUCCESS;
}

export extern "C++" class object;

export struct name_entry {
    ~name_entry();

    void acquire() {
        refcount++;
    }

    void release() {
        if (--refcount == 0)
            delete this;
    }

    static void* operator new(size_t size, size_t extra) {
        return ::operator new(size + extra);
    }

    static void operator delete(void* p) {
        ::operator delete(p);
    }

    list_entry le;
    atomic<unsigned int> refcount = 1;
    object* obj = nullptr;
    unsigned int index;
    uint64_t creation_time;
    uid_t uid = 0;
    gid_t gid = 0;
    uint32_t mode = 0644;
    size_t name_len;
    char name[];
};

export
extern "C++"
class object {
public:
    object(enum object_type type) : type(type) { }

    void acquire() {
        refcount++;
    }

    bool try_acquire() {
        auto old = refcount.load(memory_order_relaxed);

        do {
            if (old == 0)
                return false;
        } while (!refcount.compare_exchange_weak(old, old + 1, memory_order_acquire, memory_order_relaxed));

        return true;
    }

    enum object_type type;
    atomic<unsigned int> refcount = 1;
    atomic<unsigned int> handle_count = 0;
    name_entry* name = nullptr;
    bool persistent = false;
};

export
extern "C++"
class sync_object : public object {
public:
    sync_object(object_type type, bool signalled) : object(type), signalled(signalled) { }

    bool signalled;
    list_entry waiters = { &waiters, &waiters };
};

export
template<typename T>
concept is_sync_object = derived_from<T, sync_object>;

export
extern "C++"
class rw_sync_object : public sync_object {
public:
    rw_sync_object(object_type type, bool signalled, bool write_signalled) : sync_object(type, signalled), write_signalled(write_signalled) { }

    bool write_signalled;
    bool hangup = false;
};

export
template<typename T>
concept is_rw_sync_object = derived_from<T, rw_sync_object>;

export
template<typename T>
concept object_has_on_wake = requires(T t) {
    { t.on_wake() };
};

export
template<typename T>
concept is_writable_object_with_offset = requires(T t, span<const span<const uint8_t>> v, uint64_t offset, uint64_t& written_bytes) {
    { t.write(v, offset, written_bytes) } -> convertible_to<NTSTATUS>;
};

export
template<typename T>
concept is_writable_object_without_offset = requires(T t, span<const span<const uint8_t>> v, uint64_t& written_bytes) {
    { t.write(v, written_bytes) } -> convertible_to<NTSTATUS>;
};

// FIXME - async reads and writes (specifying event)

export
template<typename T>
concept is_readable_object_with_offset = requires(T t, span<const span<uint8_t>> v, uint64_t offset, uint64_t& read_bytes) {
    { t.read(v, offset, read_bytes) } -> convertible_to<NTSTATUS>;
};

export
template<typename T>
concept is_readable_object_without_offset = requires(T t, span<const span<uint8_t>> v, uint64_t& read_bytes) {
    { t.read(v, read_bytes) } -> convertible_to<NTSTATUS>;
};

export
template<typename T>
concept has_ioctls = requires(T t, uint32_t code, span<const uint8_t> inbuf, span<uint8_t> outbuf, uintptr_t& written, ACCESS_MASK access_mask) {
    { t.ioctl(code, inbuf, outbuf, written, access_mask) } -> convertible_to<NTSTATUS>;
};

export
template<typename T>
concept has_exclusive_field = is_same_v<decltype(T::exclusive), bool>;

export
template<typename T>
concept has_get_sync_object = requires(T t) {
    { t.get_sync_object() } -> same_as<sync_object&>;
};

export
template<typename T>
concept has_get_rw_sync_object = requires(T t) {
    { t.get_rw_sync_object() } -> same_as<rw_sync_object&>;
};

export
template<typename T>
concept has_handle_closed = requires(T t, object& proc) {
    { t.handle_closed(proc) };
};

export
template<typename T>
concept has_last_handle_closed = requires(T t) {
    { t.last_handle_closed() };
};

export
template<typename T>
concept is_nonblocking_readable_object = requires(T t, span<const span<uint8_t>> v, uint64_t& read_bytes) {
    { t.read_nonblock(v, read_bytes) } -> convertible_to<NTSTATUS>;
};

export
template<typename T>
concept is_nonblocking_writable_object = requires(T t, span<const span<const uint8_t>> v, uint64_t& written_bytes) {
    { t.write_nonblock(v, written_bytes) } -> convertible_to<NTSTATUS>;
};

export template<object_can_have_handle T>
ACCESS_MASK mode_to_access_mask(uint32_t mode, uid_t uid, gid_t gid);
