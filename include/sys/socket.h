// SPDX-License-Identifier: MIT
#pragma once

#include <stdint.h>
#include <stddef.h>
#include <sys/types.h>
#include <sys/uio.h>

typedef uint16_t sa_family_t;
typedef int socklen_t;

struct sockaddr {
   sa_family_t sa_family;
   char sa_data[14];
};

struct sockaddr_storage {
   sa_family_t ss_family;
   uint8_t padding[128 - sizeof(sa_family_t)];
} __attribute__ ((aligned (8)));

struct linger {
   int l_onoff;
   int l_linger;
};

struct msghdr {
    void* msg_name;
    socklen_t msg_namelen;
    struct iovec* msg_iov;
    int msg_iovlen;
    void* msg_control;
    socklen_t msg_controllen;
    int msg_flags;
};

struct cmsghdr {
    socklen_t cmsg_len;
    int cmsg_level;
    int cmsg_type;
    int __cmsg_pad;
};

#define SCM_RIGHTS 1

#define __CMSG_ALIGN(len) (((len) + sizeof(size_t) - 1) & ~(sizeof(size_t) - 1))
#define CMSG_DATA(cmsg) ((unsigned char*)((struct cmsghdr*)(cmsg) + 1))
#define CMSG_LEN(len) (sizeof(struct cmsghdr) + (len))
#define CMSG_SPACE(len) (sizeof(struct cmsghdr) + __CMSG_ALIGN(len))
#define CMSG_FIRSTHDR(mhdr) \
    ((size_t)(mhdr)->msg_controllen >= sizeof(struct cmsghdr) \
        ? (struct cmsghdr*)(mhdr)->msg_control : (struct cmsghdr*)NULL)
#define CMSG_NXTHDR(mhdr, cmsg) \
    (((char*)(cmsg) + __CMSG_ALIGN((cmsg)->cmsg_len) + sizeof(struct cmsghdr) > \
      (char*)(mhdr)->msg_control + (mhdr)->msg_controllen) \
        ? (struct cmsghdr*)NULL \
        : (struct cmsghdr*)((char*)(cmsg) + __CMSG_ALIGN((cmsg)->cmsg_len)))

#define AF_UNSPEC 0
#define AF_UNIX 1
#define AF_INET 2
#define AF_INET6 23

#define PF_UNSPEC AF_UNSPEC
#define PF_INET AF_INET
#define PF_INET6 AF_INET6

#define SOCK_STREAM 1
#define SOCK_DGRAM 2
#define SOCK_RAW 3
#define SOCK_RDM 4
#define SOCK_SEQPACKET 5

#define SOCK_CLOEXEC 8
#define SOCK_NONBLOCK 16

#define SOL_SOCKET 0xffff

#define SO_DEBUG 0x0001
#define SO_ACCEPTCONN 0x0002
#define SO_REUSEADDR 0x0004
#define SO_KEEPALIVE 0x0008
#define SO_DONTROUTE 0x0010
#define SO_BROADCAST 0x0020
#define SO_USELOOPBACK 0x0040
#define SO_LINGER 0x0080
#define SO_OOBINLINE 0x0100

#define SO_SNDBUF 0x1001
#define SO_RCVBUF 0x1002
#define SO_SNDLOWAT 0x1003
#define SO_RCVLOWAT 0x1004
#define SO_SNDTIMEO 0x1005
#define SO_RCVTIMEO 0x1006
#define SO_ERROR 0x1007
#define SO_TYPE 0x1008
#define SO_MN_GET_TOKEN 0x4d4e0001

#define MSG_PEEK (1 << 0)
#define MSG_CTRUNC (1 << 1)
#define MSG_TRUNC (1 << 2)
#define MSG_NOSIGNAL (1 << 3)
#define MSG_OOB (1 << 4)
#define MSG_EOR (1 << 5)

#define SHUT_RD 0
#define SHUT_WR 1
#define SHUT_RDWR 2

#define SOMAXCONN 128

#ifdef __cplusplus
extern "C" {
#endif

int accept(int s, struct sockaddr* addr, socklen_t* addrlen);
int bind(int s, const struct sockaddr* addr, socklen_t addrlen);
int connect(int s, const struct sockaddr* addr, socklen_t addrlen);
int getpeername(int s, struct sockaddr* name, socklen_t* namelen);
int getsockname(int s, struct sockaddr* name, socklen_t* namelen);
int getsockopt(int s, int level, int optname, void* optval, socklen_t* optlen);
int listen(int s, int backlog);
int recv(int s, char* buf, int len, int flags);
int recvfrom(int s, char* buf, int len, int flags, struct sockaddr* from,
             socklen_t* fromlen);
int send(int s, const char* buf, int len, int flags);
int sendto(int s, const char* buf, int len, int flags, const struct sockaddr* to,
           socklen_t tolen);
int setsockopt(int s, int level, int optname, const void* optval,
               socklen_t optlen);
int socket(int af, int type, int protocol);
int shutdown(int s, int how);
int socketpair(int domain, int type, int protocol, int* socket_vector);
ssize_t recvmsg(int s, struct msghdr* msg, int flags);
ssize_t sendmsg(int s, const struct msghdr* msg, int flags);
int accept4(int s, struct sockaddr* addr, socklen_t* addrlen, int flag);

#ifdef __cplusplus
}
#endif
