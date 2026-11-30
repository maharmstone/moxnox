module;

#include <sys/types.h>

export module secctl;

export {

constexpr char SECCTL_SOCKET_PATH[] = "/run/secctl";

enum class secctl_type {
    error,
    getpwnam_request,
    getpwnam_reply,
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

}
