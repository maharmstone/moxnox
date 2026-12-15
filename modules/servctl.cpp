module;

export module servctl;

export {

constexpr char SERVCTL_SOCKET_PATH[] = "/run/servctl";

enum class servctl_type {
    error,
};

struct servctl_msg {
    servctl_type type;
};

}
