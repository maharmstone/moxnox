// SPDX-License-Identifier: MIT
module;

#include <stddef.h>
#include <stdint.h>
#include <sys/uio.h>

export module moxnox_ioctls;

import nt;
import ipv6;
import ws2_32;

enum class IOCTL_METHOD : uint8_t {
    BUFFERED = 0,
    IN_DIRECT = 1,
    OUT_DIRECT = 2,
    NEITHER = 3
};

enum class IOCTL_ACCESS : uint8_t {
    ANY = 0,
    READ = 1,
    WRITE = 2,
    READ_AND_WRITE = 3
};

static consteval uint32_t CTL_CODE(uint16_t device_type, uint32_t function,
                                   enum IOCTL_METHOD method, enum IOCTL_ACCESS access) {
    return (uint32_t)(((uint32_t)device_type << 16) | (uint32_t)((uint8_t)access << 14) | (function << 2) | (uint8_t)method);
}

static const uint16_t FILE_DEVICE_MOXNOX = 0x4d4e;

export const auto IOCTL_MOXNOX_CONSOLE_SET_CURSOR = CTL_CODE(FILE_DEVICE_MOXNOX, 1, IOCTL_METHOD::BUFFERED, IOCTL_ACCESS::ANY);
export const auto IOCTL_MOXNOX_VFSCTL_MOUNT = CTL_CODE(FILE_DEVICE_MOXNOX, 2, IOCTL_METHOD::BUFFERED, IOCTL_ACCESS::ANY);
export const auto IOCTL_MOXNOX_VFSCTL_LIST_MOUNTS = CTL_CODE(FILE_DEVICE_MOXNOX, 3, IOCTL_METHOD::BUFFERED, IOCTL_ACCESS::ANY);
export const auto IOCTL_MOXNOX_VFSCTL_GET_MOUNT_INFO = CTL_CODE(FILE_DEVICE_MOXNOX, 4, IOCTL_METHOD::BUFFERED, IOCTL_ACCESS::ANY);
export const auto IOCTL_MOXNOX_VFSCTL_UNMOUNT = CTL_CODE(FILE_DEVICE_MOXNOX, 5, IOCTL_METHOD::BUFFERED, IOCTL_ACCESS::ANY);
export const auto IOCTL_MOXNOX_NETCTL_SOCKET = CTL_CODE(FILE_DEVICE_MOXNOX, 6, IOCTL_METHOD::BUFFERED, IOCTL_ACCESS::ANY);
export const auto IOCTL_MOXNOX_NETCTL_GET_NETIF_COUNT = CTL_CODE(FILE_DEVICE_MOXNOX, 9, IOCTL_METHOD::BUFFERED, IOCTL_ACCESS::ANY);
export const auto IOCTL_MOXNOX_NETCTL_GET_NETIF_IDS = CTL_CODE(FILE_DEVICE_MOXNOX, 10, IOCTL_METHOD::BUFFERED, IOCTL_ACCESS::ANY);
export const auto IOCTL_MOXNOX_NETCTL_GET_NETIF_INFO = CTL_CODE(FILE_DEVICE_MOXNOX, 11, IOCTL_METHOD::BUFFERED, IOCTL_ACCESS::ANY);
export const auto IOCTL_MOXNOX_NETCTL_GET_NETIF_BY_NAME = CTL_CODE(FILE_DEVICE_MOXNOX, 12, IOCTL_METHOD::BUFFERED, IOCTL_ACCESS::ANY);
export const auto IOCTL_MOXNOX_NETCTL_GET_NETIF_IP_COUNT = CTL_CODE(FILE_DEVICE_MOXNOX, 13, IOCTL_METHOD::BUFFERED, IOCTL_ACCESS::ANY);
export const auto IOCTL_MOXNOX_NETCTL_GET_NETIF_IPS = CTL_CODE(FILE_DEVICE_MOXNOX, 14, IOCTL_METHOD::BUFFERED, IOCTL_ACCESS::ANY);
export const auto IOCTL_MOXNOX_SOCKET_BIND = CTL_CODE(FILE_DEVICE_MOXNOX, 15, IOCTL_METHOD::BUFFERED, IOCTL_ACCESS::ANY);
export const auto IOCTL_MOXNOX_SOCKET_CONNECT = CTL_CODE(FILE_DEVICE_MOXNOX, 16, IOCTL_METHOD::BUFFERED, IOCTL_ACCESS::ANY);
export const auto IOCTL_MOXNOX_SOCKET_LISTEN = CTL_CODE(FILE_DEVICE_MOXNOX, 17, IOCTL_METHOD::BUFFERED, IOCTL_ACCESS::ANY);
export const auto IOCTL_MOXNOX_SOCKET_ACCEPT = CTL_CODE(FILE_DEVICE_MOXNOX, 18, IOCTL_METHOD::BUFFERED, IOCTL_ACCESS::ANY);
export const auto IOCTL_MOXNOX_EVDEV_GET_ABSINFO = CTL_CODE(FILE_DEVICE_MOXNOX, 19, IOCTL_METHOD::BUFFERED, IOCTL_ACCESS::ANY);
export const auto IOCTL_MOXNOX_FB_SET_CURSOR = CTL_CODE(FILE_DEVICE_MOXNOX, 20, IOCTL_METHOD::BUFFERED, IOCTL_ACCESS::ANY);
export const auto IOCTL_MOXNOX_FB_MOVE_CURSOR = CTL_CODE(FILE_DEVICE_MOXNOX, 21, IOCTL_METHOD::BUFFERED, IOCTL_ACCESS::ANY);
export const auto IOCTL_MOXNOX_PTYCTL_CREATE_PTY = CTL_CODE(FILE_DEVICE_MOXNOX, 22, IOCTL_METHOD::BUFFERED, IOCTL_ACCESS::ANY);
export const auto IOCTL_MOXNOX_PTY_ISATTY = CTL_CODE(FILE_DEVICE_MOXNOX, 23, IOCTL_METHOD::BUFFERED, IOCTL_ACCESS::ANY);
export const auto IOCTL_MOXNOX_PTY_TCGETATTR = CTL_CODE(FILE_DEVICE_MOXNOX, 24, IOCTL_METHOD::BUFFERED, IOCTL_ACCESS::ANY);
export const auto IOCTL_MOXNOX_PTY_TCSETATTR = CTL_CODE(FILE_DEVICE_MOXNOX, 25, IOCTL_METHOD::BUFFERED, IOCTL_ACCESS::ANY);
export const auto IOCTL_MOXNOX_PTY_TCSETATTR_FLUSH = CTL_CODE(FILE_DEVICE_MOXNOX, 26, IOCTL_METHOD::BUFFERED, IOCTL_ACCESS::ANY);
export const auto IOCTL_MOXNOX_PTY_TCFLUSH = CTL_CODE(FILE_DEVICE_MOXNOX, 27, IOCTL_METHOD::BUFFERED, IOCTL_ACCESS::ANY);
export const auto IOCTL_MOXNOX_PTY_SET_FOREGROUND_PROCESS_GROUP = CTL_CODE(FILE_DEVICE_MOXNOX, 28, IOCTL_METHOD::BUFFERED, IOCTL_ACCESS::ANY);
export const auto IOCTL_MOXNOX_PTY_GET_INFO_STREAM = CTL_CODE(FILE_DEVICE_MOXNOX, 29, IOCTL_METHOD::BUFFERED, IOCTL_ACCESS::ANY);
export const auto IOCTL_MOXNOX_PTY_GET_SIZE = CTL_CODE(FILE_DEVICE_MOXNOX, 30, IOCTL_METHOD::BUFFERED, IOCTL_ACCESS::ANY);
export const auto IOCTL_MOXNOX_PTY_SET_SIZE = CTL_CODE(FILE_DEVICE_MOXNOX, 31, IOCTL_METHOD::BUFFERED, IOCTL_ACCESS::ANY);
export const auto IOCTL_MOXNOX_SOCKET_GETSOCKNAME = CTL_CODE(FILE_DEVICE_MOXNOX, 32, IOCTL_METHOD::BUFFERED, IOCTL_ACCESS::ANY);
export const auto IOCTL_MOXNOX_SOCKET_GETPEERNAME = CTL_CODE(FILE_DEVICE_MOXNOX, 33, IOCTL_METHOD::BUFFERED, IOCTL_ACCESS::ANY);
export const auto IOCTL_MOXNOX_SOCKET_GETSOCKOPT = CTL_CODE(FILE_DEVICE_MOXNOX, 34, IOCTL_METHOD::BUFFERED, IOCTL_ACCESS::ANY);
export const auto IOCTL_MOXNOX_SOCKET_SETSOCKOPT = CTL_CODE(FILE_DEVICE_MOXNOX, 35, IOCTL_METHOD::BUFFERED, IOCTL_ACCESS::ANY);
export const auto IOCTL_MOXNOX_SOCKET_SHUTDOWN = CTL_CODE(FILE_DEVICE_MOXNOX, 37, IOCTL_METHOD::BUFFERED, IOCTL_ACCESS::ANY);
export const auto IOCTL_MOXNOX_PTY_GET_FOREGROUND_PROCESS_GROUP = CTL_CODE(FILE_DEVICE_MOXNOX, 38, IOCTL_METHOD::BUFFERED, IOCTL_ACCESS::ANY);
export const auto IOCTL_MOXNOX_FB_CREATE_FRAMEBUFFER = CTL_CODE(FILE_DEVICE_MOXNOX, 39, IOCTL_METHOD::BUFFERED, IOCTL_ACCESS::ANY);
export const auto IOCTL_MOXNOX_FB_SET_ACTIVE = CTL_CODE(FILE_DEVICE_MOXNOX, 40, IOCTL_METHOD::BUFFERED, IOCTL_ACCESS::ANY);
export const auto IOCTL_MOXNOX_FILE_READV = CTL_CODE(FILE_DEVICE_MOXNOX, 41, IOCTL_METHOD::BUFFERED, IOCTL_ACCESS::ANY);
export const auto IOCTL_MOXNOX_FILE_WRITEV = CTL_CODE(FILE_DEVICE_MOXNOX, 42, IOCTL_METHOD::BUFFERED, IOCTL_ACCESS::ANY);
export const auto IOCTL_MOXNOX_TRACECTL_ENABLE = CTL_CODE(FILE_DEVICE_MOXNOX, 43, IOCTL_METHOD::BUFFERED, IOCTL_ACCESS::ANY);
export const auto IOCTL_MOXNOX_TRACECTL_DISABLE = CTL_CODE(FILE_DEVICE_MOXNOX, 44, IOCTL_METHOD::BUFFERED, IOCTL_ACCESS::ANY);
export const auto IOCTL_MOXNOX_SOCKET_SENDMSG = CTL_CODE(FILE_DEVICE_MOXNOX, 45, IOCTL_METHOD::BUFFERED, IOCTL_ACCESS::ANY);
export const auto IOCTL_MOXNOX_SOCKET_RECVMSG = CTL_CODE(FILE_DEVICE_MOXNOX, 46, IOCTL_METHOD::BUFFERED, IOCTL_ACCESS::ANY);
export const auto IOCTL_MOXNOX_PTY_GET_CLIENT = CTL_CODE(FILE_DEVICE_MOXNOX, 47, IOCTL_METHOD::BUFFERED, IOCTL_ACCESS::ANY);
export const auto IOCTL_MOXNOX_NETCTL_SOCKETPAIR = CTL_CODE(FILE_DEVICE_MOXNOX, 48, IOCTL_METHOD::BUFFERED, IOCTL_ACCESS::ANY);
export const auto IOCTL_MOXNOX_NETCTL_SETHOSTNAME = CTL_CODE(FILE_DEVICE_MOXNOX, 49, IOCTL_METHOD::BUFFERED, IOCTL_ACCESS::ANY);

export struct MOXNOX_SET_CURSOR {
    uint32_t x;
    uint32_t y;
    bool enabled;
};

export constexpr uint32_t MOXNOX_VFSCTL_MOUNT_READONLY = 0x1;

export struct MOXNOX_VFSCTL_MOUNT {
    uint32_t mount_type;
    HANDLE source;
    HANDLE directory;
    uint32_t options;
    // FIXME - miscellaneous options?
};

export struct MOXNOX_VFSCTL_LIST_MOUNTS {
    uint64_t num;
    uint64_t ids[0];
};

export struct MOXNOX_VFSCTL_MOUNT_INFO {
    uint32_t source;
    uint32_t directory;
    uint32_t type;
    // FIXME - options
};

export const uint32_t MOXNOX_VFSCTL_UNMOUNT_FLAGS_FORCE = 0x00000001;

export struct MOXNOX_VFSCTL_UNMOUNT {
    uint32_t flags;
    size_t path_len;
    char path[0];
};

export struct MOXNOX_NETCTL_SOCKET {
    int af;
    int type;
    int protocol;
    HANDLE* h;
};

export struct MOXNOX_SOCKET_RECVMSG {
    const iovec* vec;
    size_t vec_count;
    int flags;
    void* from;
    size_t* fromlen;
    size_t* recv_bytes;
    size_t* num_handles;
    HANDLE* handles;
};

export struct MOXNOX_SOCKET_SENDMSG {
    const iovec* vec;
    size_t vec_count;
    int flags;
    const void* to;
    size_t tolen;
    size_t* sent_bytes;
    size_t num_handles;
    HANDLE handles[0];
};

export struct MOXNOX_SOCKET_ACCEPT_IN {
    void* addr;
    int addrlen;
};

export struct MOXNOX_SOCKET_ACCEPT_OUT {
    HANDLE sock;
    int addrlen;
};

export struct MOXNOX_NETCTL_GET_NETIF_COUNT {
    uint32_t count;
};

export struct MOXNOX_NETCTL_GET_NETIF_IDS {
    uint32_t count;
    uint32_t id[0];
};

export struct MOXNOX_NETCTL_GET_NETIF_INFO {
    char name[16];
    ipv6_address ll_addr;
    uint64_t rx_packets;
    uint64_t rx_bytes;
    uint64_t tx_packets;
    uint64_t tx_bytes;
};

export struct MOXNOX_NETCTL_GET_NETIF_BY_NAME {
    char name[16];
};

export struct MOXNOX_NETCTL_GET_NETIF_IPS {
    uint32_t count;
    ipv6_address ip[0];
};

export struct MOXNOX_IOCTL_EVDEV_MULTIPLEXER_GET_ABSINFO {
    uint32_t id;
    uint32_t code;
};

export struct MOXNOX_IOCTL_FB_SET_CURSOR {
    uint16_t width;
    uint16_t height;
    uint16_t hotspot_x;
    uint16_t hotspot_y;
    uint32_t* data;
};

export struct MOXNOX_IOCTL_FB_MOVE_CURSOR {
    uint16_t x;
    uint16_t y;
};

export struct MOXNOX_IOCTL_PTYCTL_CREATE_PTY_IN {
    uint16_t cols;
    uint16_t rows;
};

export struct MOXNOX_IOCTL_PTYCTL_CREATE_PTY_OUT {
    HANDLE server_handle;
    HANDLE client_handle;
};

export enum pty_info_type {
    suspend
};

export struct pty_info_event {
    pty_info_type type;
};

export struct MOXNOX_IOCTL_PTY_GET_SIZE {
    uint16_t cols;
    uint16_t rows;
};

export struct MOXNOX_SOCKET_GETSOCKNAME {
    void* addr;
    size_t addrlen;
};

export struct MOXNOX_SOCKET_GETSOCKOPT {
    int level;
    int optname;
    void* optval;
    socklen_t* optlen;
};

export struct MOXNOX_SOCKET_SETSOCKOPT {
    int level;
    int optname;
    const void* optval;
    socklen_t optlen;
};

export struct MOXNOX_SOCKETPAIR_IN {
    int domain;
    int type;
    int protocol;
};

export struct MOXNOX_SOCKETPAIR_OUT {
    HANDLE h1;
    HANDLE h2;
};

export struct MOXNOX_NETCTL_SETHOSTNAME {
    char name[];
};
