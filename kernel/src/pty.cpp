// SPDX-License-Identifier: GPL-2.0-only
module;

#include <span>
#include <stdint.h>

export module pty;

import nt;
import chardev;
import object_ref;
import moxnox_ioctls;
import pipe;
import spinlock;
import termios;
import rwsem;
import process;
import list;

using namespace std;

export class pty_client : public chardev {
public:
    pty_client(pipe& recv_pipe, pipe& send_pipe, uint16_t cols, uint16_t rows);
    ~pty_client();

    nt_status read(span<const span<uint8_t>> v, uint64_t& read_bytes) override {
        return do_read<false>(v, read_bytes);
    }

    nt_status read_nonblock(span<const span<uint8_t>> v, uint64_t& read_bytes) override {
        return do_read<true>(v, read_bytes);
    }

    nt_status write(span<const span<const uint8_t>> v,
                    uint64_t& written_bytes) override {
        return do_write<false>(v, written_bytes);
    }

    nt_status write_nonblock(span<const span<const uint8_t>> v,
                             uint64_t& written_bytes) override {
        return do_write<true>(v, written_bytes);
    }

    sync_object& get_sync_object() override;
    nt_status ioctl(uint32_t code, span<const uint8_t> inbuf,
                    span<uint8_t> outbuf, uintptr_t& written,
                    ACCESS_MASK access_mask) override;
    void last_handle_closed() override;
    nt_status userspace_open(object_ref&) override;

    void server_disconnected();
    nt_status canonical_write(span<const uint8_t> s, uint64_t& written_bytes);
    void post_info_event(pty_info_type type);

    nt_status tcgetattr(span<uint8_t> outbuf, uintptr_t& written);
    nt_status tcsetattr(span<const uint8_t> inbuf, bool flush);
    nt_status tcflush(span<const uint8_t> inbuf);
    nt_status set_size(span<const uint8_t> inbuf);
    nt_status get_size(span<uint8_t> outbuf, uintptr_t& written);
    nt_status get_fg_pg(span<uint8_t> outbuf, uintptr_t& written);

    pipe& recv_pipe;
    pipe& send_pipe;
    spinlock size_lock;
    uint16_t cols;
    uint16_t rows;
    bool disconnected = false;
    termios settings;
    bool no_open_handles = true;

    spinlock fg_pg_lock;
    process_group* fg_pg = nullptr;

    rwsem input_buffer_lock;
    array<char, 4096> input_buffer;
    size_t input_buffer_valid = 0;
    object_ref server;

    spinlock info_streams_lock;
    list_entry info_streams = { &info_streams, &info_streams };
    rwsem info_mutex;

private:
    template<bool NONBLOCK>
    nt_status do_read(span<const span<uint8_t>> v, uint64_t& read_bytes);

    template<bool NONBLOCK>
    nt_status do_write(span<const span<const uint8_t>> v, uint64_t& written_bytes);

    nt_status set_fg_pg(span<const uint8_t> inbuf);
    nt_status get_info_stream(span<uint8_t> outbuf);
    size_t process_canonical_input(span<const uint8_t> new_data, uint8_t* echo_buf,
                                   bool& found_eof);
};

export bool create_dev_ptyctl();
