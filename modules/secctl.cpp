module;

#include <sys/types.h>

export module secctl;

import nt;

export {

constexpr char SECCTL_SOCKET_PATH[] = "/run/secctl";

constexpr uid_t UID_NOBODY = -2;
constexpr SID_IDENTIFIER_AUTHORITY SID_AUTH = { 0, 0, 0, 0, 0, 22 };

enum class secctl_type {
    error,
    getpwnam_request,
    getpwnam_reply,
    getpwuid_request,
    getpwuid_reply,
};

struct secctl_msg {
    secctl_type type;
};

struct getpwnam_request : secctl_msg {
    size_t name_len;
    char name[];
};

struct getpwnam_reply : secctl_msg {
    uid_t uid;
    gid_t gid;
    size_t name_len;
    size_t dir_len;
    size_t shell_len;
    char buf[];
};

struct getpwuid_request : secctl_msg {
    uid_t uid;
};

struct getpwuid_reply : secctl_msg {
    gid_t gid;
    size_t name_len;
    size_t dir_len;
    size_t shell_len;
    char buf[];
};

}
