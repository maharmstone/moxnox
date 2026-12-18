module;

#include <stddef.h>
#include <span>
#include <string_view>

export module servctl;

import format;

using namespace std;

export {

constexpr char SERVCTL_SOCKET_PATH[] = "/run/servctl";

enum class servctl_type {
    error,
    list_request,
    list_reply,
    query_request,
    query_reply_daemon,
    no_such_service_reply,
    stop_request,
    stop_reply,
    service_not_running_reply,
    start_request,
    start_reply,
    service_already_running_reply,
    service_failed_reply,
    add_request_daemon,
    add_reply,
    remove_request,
    remove_reply,
    query_reply_mount,
    add_request_mount,
    enable_request,
    enable_reply,
    halt_request,
    reboot_request,
};

struct servctl_msg {
    servctl_type type;
};

struct list_request : servctl_msg {
};

struct list_reply : servctl_msg {
    char buf[];
};

struct query_request : servctl_msg {
    char name[];
};

enum class service_status {
    stopped,
    running,
    failed,
    crashed,
};

struct query_reply_base : servctl_msg {
    service_status status;
    bool enabled;
};

struct query_reply_daemon : query_reply_base {
    size_t command_len;
    size_t stdin_len;
    size_t stdout_len;
    size_t stderr_len;
    size_t num_privileges;
    char buf[];
};

struct no_such_service_reply : servctl_msg {
};

struct stop_request : servctl_msg {
    char name[];
};

struct stop_reply : servctl_msg {
};

struct service_not_running_reply : servctl_msg {
};

struct start_request : servctl_msg {
    char name[];
};

struct start_reply : servctl_msg {
};

struct service_already_running_reply : servctl_msg {
};

struct service_failed_reply : servctl_msg {
};

struct add_request_daemon : servctl_msg {
    bool enabled;
    size_t name_len;
    size_t command_len;
    size_t stdin_len;
    size_t stdout_len;
    size_t stderr_len;
    size_t num_privileges;
    char buf[];
};

struct add_reply : servctl_msg {
};

struct remove_request : servctl_msg {
    char name[];
};

struct remove_reply : servctl_msg {
};

struct query_reply_mount : query_reply_base {
    size_t block_device_len;
    size_t directory_len;
    size_t filesystem_len;
    char buf[];
};

struct add_request_mount : servctl_msg {
    bool enabled;
    size_t name_len;
    size_t block_device_len;
    size_t directory_len;
    size_t filesystem_len;
    char buf[];
};

struct enable_request : servctl_msg {
    bool enable;
    char name[];
};

struct enable_reply : servctl_msg {
};

struct halt_request : servctl_msg {
};

struct reboot_request : servctl_msg {
};

span<char> do_format_arg(span<char> sp, string_view, service_status arg) {
    switch (arg) {
        using enum service_status;

        case stopped:
            return do_format_arg(sp, "", "stopped");
        case running:
            return do_format_arg(sp, "", "running");
        case failed:
            return do_format_arg(sp, "", "failed");
        case crashed:
            return do_format_arg(sp, "", "crashed");
        default:
            return do_format_arg(sp, "", (unsigned int)arg);
    }
}

template<>
consteval bool format_spec_valid<service_status>(string_view fmt) {
    return fmt.empty();
}

}
