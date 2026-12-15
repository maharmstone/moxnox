module;

export module servctl;

export {

constexpr char SERVCTL_SOCKET_PATH[] = "/run/servctl";

enum class servctl_type {
    error,
    list_request,
    list_reply,
};

struct servctl_msg {
    servctl_type type;
};

struct list_request : servctl_msg {
};

struct list_reply : servctl_msg {
    char buf[];
};

}
