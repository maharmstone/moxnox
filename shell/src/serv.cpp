// SPDX-License-Identifier: GPL-2.0-only
#include <string.h>
#include <string_view>
#include <span>
#include <vector>
#include <memory>
#include <sys/un.h>
#include <sys/socket.h>
#include <unistd.h>

import nt;
import print;
import servctl;
import pagesize;
import unique_fd;
import ucrtbase;
import secctl;

#undef errno
import errno;

using namespace std;

static unique_fd open_socket() {
    unique_fd sock;
    sockaddr_un un;

    un.sun_family = AF_UNIX;
    strcpy(un.sun_path, SERVCTL_SOCKET_PATH);

    if (auto fd = socket(AF_UNIX, SOCK_SEQPACKET, 0); fd < 0) {
        print_stderr("socket failed (errno {})\n", errno_to_string_view(*_errno()));
        return {};
    } else
        sock.reset(fd);

    if (connect(sock.get(), (sockaddr*)&un, sizeof(un))) {
        print_stderr("connect failed (errno {})\n", errno_to_string_view(*_errno()));
        return {};
    }

    return sock;
}

static bool check_privilege() {
    nt_status status;
    uint32_t retlen;
    unique_ptr<uint8_t[]> privsbuf;

    status = NtQueryInformationToken(NtCurrentThreadEffectiveToken(),
                                     TOKEN_INFORMATION_CLASS::Privileges,
                                     nullptr, 0, &retlen);
    if (status != nt_status::BUFFER_TOO_SMALL) {
        print_stderr("NtQueryInformationToken returned {}\n", status);
        return false;
    }

    privsbuf.reset(new uint8_t[retlen]);
    if (!privsbuf) {
        print_stderr("new failed\n");
        return false;
    }

    auto& privs = *(TOKEN_PRIVILEGES*)privsbuf.get();

    status = NtQueryInformationToken(NtCurrentThreadEffectiveToken(),
                                     TOKEN_INFORMATION_CLASS::Privileges,
                                     &privs, retlen, &retlen);
    if (!success(status)) {
        print_stderr("NtQueryInformationToken returned {}\n", status);
        return false;
    }

    for (size_t i = 0; i < privs.PrivilegeCount; i++) {
        if (privs.Privileges[i].Luid.LowPart == tcb_privilege.LowPart &&
            privs.Privileges[i].Luid.HighPart == tcb_privilege.HighPart) {
            return true;
        }
    }

    return false;
}

static int list_services() {
    list_request req;
    uint8_t reply[PAGE_SIZE];

    auto sock = open_socket();
    if (!sock)
        return 1;

    req.type = servctl_type::list_request;

    if (auto ret = send(sock.get(), (char*)&req, (int)sizeof(req), 0); ret < 0) {
        print_stderr("send failed (errno {})\n", errno_to_string_view(*_errno()));
        return 1;
    }

    auto bytes = recv(sock.get(), (char*)reply, sizeof(reply), 0);
    if (bytes < 0) {
        print_stderr("recv failed (errno {})\n", errno_to_string_view(*_errno()));
        return 1;
    }

    if ((size_t)bytes < sizeof(servctl_msg)) {
        print_stderr("received {} bytes, expected at least {}\n", bytes,
                     sizeof(servctl_msg));
        return 1;
    }

    auto& msg = *(servctl_msg*)reply;

    if (msg.type == servctl_type::error) {
        print_stderr("unspecified error\n");
        return 1;
    } else if (msg.type != servctl_type::list_reply) {
        print_stderr("received unexpected reply type\n");
        return 1;
    }

    auto& msg2 = *(list_reply*)reply;

    span sp(msg2.buf, bytes - offsetof(list_reply, buf));

    vector<string> servs;

    while (!sp.empty()) {
        auto sv = string_view(sp.data(), sp.size());

        if (auto zero = sv.find('\0'); zero != string_view::npos) {
            sv = string_view(sp.data(), zero);
            sp = span(sp.data() + zero + 1, sp.size() - zero - 1);
        } else
            sp = span<char>();

        if (sv.empty())
            continue;

        servs.emplace_back(sv);
    }

    string req2;

    bool tty = isatty(STDOUT_FILENO);

    for (const auto& s : servs) {
        size_t len = offsetof(query_request, name) + s.size();

        if (req2.size() < len)
            req2.resize(len);

        auto& qr = *(query_request*)req2.data();

        qr.type = servctl_type::query_request;
        memcpy(qr.name, s.data(), s.size());

        if (auto ret = send(sock.get(), (char*)&qr, (int)len, 0); ret < 0) {
            print_stderr("send failed (errno {})\n", errno_to_string_view(*_errno()));
            return 1;
        }

        auto bytes = recv(sock.get(), (char*)reply, sizeof(reply), 0);
        if (bytes < 0) {
            print_stderr("recv failed (errno {})\n", errno_to_string_view(*_errno()));
            return 1;
        }

        if ((size_t)bytes < sizeof(servctl_msg)) {
            print_stderr("received {} bytes, expected at least {}\n", bytes,
                         sizeof(servctl_msg));
            return 1;
        }

        auto& msg = *(servctl_msg*)reply;

        if (msg.type == servctl_type::error) {
            print_stderr("unspecified error\n");
            return 1;
        } else if (msg.type == servctl_type::no_such_service_reply) {
            print_stderr("no such service\n");
            return 1;
        } else if (msg.type != servctl_type::query_reply_daemon) {
            print_stderr("received unexpected reply type\n");
            return 1;
        }

        auto& msg2 = *(query_reply_base*)reply;

        if ((size_t)bytes < sizeof(query_reply_base)) {
            print_stderr("received {} bytes, expected at least {}\n", bytes,
                         sizeof(query_reply_base));
            return 1;
        }

        print("{}", s);

        switch (msg2.status) {
            using enum service_status;

            case stopped:
                if (tty)
                    print("\e[9999C\e[10D[ stopped ]\n");
                else
                    print("\t\t\t[ stopped ]\n");
                break;

            case running:
                if (tty)
                    print("\e[9999C\e[10D[ \e[32mrunning\e[0m ]\n");
                else
                    print("\t\t\t[ running ]\n");
                break;

            case failed:
                if (tty)
                    print("\e[9999C\e[9D[ \e[1;31mfailed\e[0m ]\n");
                else
                    print("\t\t\t[ failed ]\n");
                break;

            case crashed:
                if (tty)
                    print("\e[9999C\e[10D[ \e[1;31mcrashed\e[0m ]\n");
                else
                    print("\t\t\t[ crashed ]\n");
                break;
        }
    }

    return 0;
}

static void print_privilege(const LUID& priv) {
    if (priv == create_token_privilege)
        print("create_token");
    else if (priv == tcb_privilege)
        print("tcb");
    else if (priv == system_time_privilege)
        print("system_time");
    else if (priv == backup_privilege)
        print("backup");
    else if (priv == restore_privilege)
        print("restore");
    else if (priv == shutdown_privilege)
        print("shutdown");
    else if (priv == debug_privilege)
        print("debug");
    else if (priv == create_global_privilege)
        print("create_global");
    else if (priv == logon_privilege)
        print("logon");
    else if (priv == trace_privilege)
        print("trace");
    else if (priv == mount_privilege)
        print("mount");
    else
        print("{}", priv);
}

static int query_service(const char* name) {
    unique_ptr<uint8_t[]> buf;
    uint8_t reply[PAGE_SIZE];

    string_view sv = name;

    auto sock = open_socket();
    if (!sock)
        return 1;

    buf.reset(new uint8_t[offsetof(query_request, name) + sv.size()]);
    if (!buf) {
        print_stderr("new failed\n");
        return 1;
    }

    auto& req = *(query_request*)buf.get();

    req.type = servctl_type::query_request;
    memcpy(req.name, sv.data(), sv.size());

    if (auto ret = send(sock.get(), (char*)&req, (int)(offsetof(query_request, name) + sv.size()), 0); ret < 0) {
        print_stderr("send failed (errno {})\n", errno_to_string_view(*_errno()));
        return 1;
    }

    auto bytes = recv(sock.get(), (char*)reply, sizeof(reply), 0);
    if (bytes < 0) {
        print_stderr("recv failed (errno {})\n", errno_to_string_view(*_errno()));
        return 1;
    }

    if ((size_t)bytes < sizeof(servctl_msg)) {
        print_stderr("received {} bytes, expected at least {}\n", bytes,
                     sizeof(servctl_msg));
        return 1;
    }

    auto& msg = *(servctl_msg*)reply;

    if (msg.type == servctl_type::error) {
        print_stderr("unspecified error\n");
        return 1;
    } else if (msg.type == servctl_type::no_such_service_reply) {
        print_stderr("no such service\n");
        return 1;
    } else if (msg.type != servctl_type::query_reply_daemon) {
        print_stderr("received unexpected reply type\n");
        return 1;
    }

    auto& msg2 = *(query_reply_daemon*)reply;

    if ((size_t)bytes < offsetof(query_reply_daemon, buf)) {
        print_stderr("received {} bytes, expected at least {}\n", bytes,
                     offsetof(query_reply_daemon, buf));
        return 1;
    }

    auto exp_len = offsetof(query_reply_daemon, buf) + msg2.command_len +
                   msg2.stdin_len + msg2.stdout_len + msg2.stderr_len +
                   (sizeof(LUID) * msg2.num_privileges);

    if ((size_t)bytes < exp_len) {
        print_stderr("received {} bytes, expected {}\n", bytes, exp_len);
        return 1;
    }

    auto command = string_view(msg2.buf, msg2.command_len);
    auto service_stdin = string_view(msg2.buf + msg2.command_len, msg2.stdin_len);
    auto service_stdout = string_view(msg2.buf + msg2.command_len + msg2.stdin_len,
                                      msg2.stdout_len);
    auto service_stderr = string_view(msg2.buf + msg2.command_len + msg2.stdin_len + msg2.stdout_len,
                                      msg2.stderr_len);
    auto privs = span<LUID>((LUID*)(msg2.buf + msg2.command_len + msg2.stdin_len + msg2.stdout_len + msg2.stderr_len),
                            msg2.num_privileges);

    print("Name: {}\n", sv);
    print("Status: {}\n", msg2.status);
    print("Enabled: {}\n", msg2.enabled ? "true" : "false");
    print("Command: {}\n", command);

    if (!service_stdin.empty())
        print("Stdin: {}\n", service_stdin);

    if (!service_stdout.empty())
        print("Stdout: {}\n", service_stdout);

    if (!service_stderr.empty())
        print("Stderr: {}\n", service_stderr);

    if (!privs.empty()) {
        bool first = true;

        print("Privileges: ");

        for (const auto& p : privs) {
            if (!first)
                print(", ");

            print_privilege(p);
            first = false;
        }

        print("\n");
    }

    return 0;
}

static int stop_service(const char* name) {
    unique_ptr<uint8_t[]> buf;
    uint8_t reply[PAGE_SIZE];

    string_view sv = name;

    if (!check_privilege()) {
        print_stderr("must have TCB privilege\n");
        return 1;
    }

    auto sock = open_socket();
    if (!sock)
        return 1;

    buf.reset(new uint8_t[offsetof(stop_request, name) + sv.size()]);
    if (!buf) {
        print_stderr("new failed\n");
        return 1;
    }

    auto& req = *(stop_request*)buf.get();

    req.type = servctl_type::stop_request;
    memcpy(req.name, sv.data(), sv.size());

    if (auto ret = send(sock.get(), (char*)&req, (int)(offsetof(stop_request, name) + sv.size()), 0); ret < 0) {
        print_stderr("send failed (errno {})\n", errno_to_string_view(*_errno()));
        return 1;
    }

    auto bytes = recv(sock.get(), (char*)reply, sizeof(reply), 0);
    if (bytes < 0) {
        print_stderr("recv failed (errno {})\n", errno_to_string_view(*_errno()));
        return 1;
    }

    if ((size_t)bytes < sizeof(servctl_msg)) {
        print_stderr("received {} bytes, expected at least {}\n", bytes,
                     sizeof(servctl_msg));
        return 1;
    }

    auto& msg = *(servctl_msg*)reply;

    if (msg.type == servctl_type::error) {
        print_stderr("unspecified error\n");
        return 1;
    } else if (msg.type == servctl_type::no_such_service_reply) {
        print_stderr("no such service\n");
        return 1;
    } else if (msg.type == servctl_type::service_not_running_reply) {
        print_stderr("service not running\n");
        return 1;
    } else if (msg.type != servctl_type::stop_reply) {
        print_stderr("received unexpected reply type\n");
        return 1;
    }

    print("{} stopped.\n", sv);

    return 0;
}

static int start_service(const char* name) {
    unique_ptr<uint8_t[]> buf;
    uint8_t reply[PAGE_SIZE];

    string_view sv = name;

    if (!check_privilege()) {
        print_stderr("must have TCB privilege\n");
        return 1;
    }

    auto sock = open_socket();
    if (!sock)
        return 1;

    buf.reset(new uint8_t[offsetof(start_request, name) + sv.size()]);
    if (!buf) {
        print_stderr("new failed\n");
        return 1;
    }

    auto& req = *(start_request*)buf.get();

    req.type = servctl_type::start_request;
    memcpy(req.name, sv.data(), sv.size());

    if (auto ret = send(sock.get(), (char*)&req, (int)(offsetof(start_request, name) + sv.size()), 0); ret < 0) {
        print_stderr("send failed (errno {})\n", errno_to_string_view(*_errno()));
        return 1;
    }

    auto bytes = recv(sock.get(), (char*)reply, sizeof(reply), 0);
    if (bytes < 0) {
        print_stderr("recv failed (errno {})\n", errno_to_string_view(*_errno()));
        return 1;
    }

    if ((size_t)bytes < sizeof(servctl_msg)) {
        print_stderr("received {} bytes, expected at least {}\n", bytes,
                     sizeof(servctl_msg));
        return 1;
    }

    auto& msg = *(servctl_msg*)reply;

    if (msg.type == servctl_type::error) {
        print_stderr("unspecified error\n");
        return 1;
    } else if (msg.type == servctl_type::no_such_service_reply) {
        print_stderr("no such service\n");
        return 1;
    } else if (msg.type == servctl_type::service_already_running_reply) {
        print_stderr("service already running\n");
        return 1;
    } else if (msg.type == servctl_type::service_failed_reply) {
        print_stderr("service failed to start\n");
        return 1;
    } else if (msg.type != servctl_type::start_reply) {
        print_stderr("received unexpected reply type\n");
        return 1;
    }

    print("{} started.\n", sv);

    return 0;
}

static int restart_service(const char* name) {
    uint8_t reply[PAGE_SIZE];

    string_view sv = name;

    if (!check_privilege()) {
        print_stderr("must have TCB privilege\n");
        return 1;
    }

    auto sock = open_socket();
    if (!sock)
        return 1;

    {
        unique_ptr<uint8_t[]> buf;
        buf.reset(new uint8_t[offsetof(stop_request, name) + sv.size()]);
        if (!buf) {
            print_stderr("new failed\n");
            return 1;
        }

        auto& req = *(stop_request*)buf.get();

        req.type = servctl_type::stop_request;
        memcpy(req.name, sv.data(), sv.size());

        if (auto ret = send(sock.get(), (char*)&req, (int)(offsetof(stop_request, name) + sv.size()), 0); ret < 0) {
            print_stderr("send failed (errno {})\n", errno_to_string_view(*_errno()));
            return 1;
        }

        auto bytes = recv(sock.get(), (char*)reply, sizeof(reply), 0);
        if (bytes < 0) {
            print_stderr("recv failed (errno {})\n", errno_to_string_view(*_errno()));
            return 1;
        }

        if ((size_t)bytes < sizeof(servctl_msg)) {
            print_stderr("received {} bytes, expected at least {}\n", bytes,
                        sizeof(servctl_msg));
            return 1;
        }

        auto& msg = *(servctl_msg*)reply;

        if (msg.type == servctl_type::error) {
            print_stderr("unspecified error\n");
            return 1;
        } else if (msg.type == servctl_type::no_such_service_reply) {
            print_stderr("no such service\n");
            return 1;
        } else if (msg.type != servctl_type::stop_reply && msg.type != servctl_type::service_not_running_reply) {
            print_stderr("received unexpected reply type\n");
            return 1;
        }
    }

    {
        unique_ptr<uint8_t[]> buf;
        buf.reset(new uint8_t[offsetof(start_request, name) + sv.size()]);
        if (!buf) {
            print_stderr("new failed\n");
            return 1;
        }

        auto& req = *(start_request*)buf.get();

        req.type = servctl_type::start_request;
        memcpy(req.name, sv.data(), sv.size());

        if (auto ret = send(sock.get(), (char*)&req, (int)(offsetof(start_request, name) + sv.size()), 0); ret < 0) {
            print_stderr("send failed (errno {})\n", errno_to_string_view(*_errno()));
            return 1;
        }

        auto bytes = recv(sock.get(), (char*)reply, sizeof(reply), 0);
        if (bytes < 0) {
            print_stderr("recv failed (errno {})\n", errno_to_string_view(*_errno()));
            return 1;
        }

        if ((size_t)bytes < sizeof(servctl_msg)) {
            print_stderr("received {} bytes, expected at least {}\n", bytes,
                        sizeof(servctl_msg));
            return 1;
        }

        auto& msg = *(servctl_msg*)reply;

        if (msg.type == servctl_type::error) {
            print_stderr("unspecified error\n");
            return 1;
        } else if (msg.type == servctl_type::no_such_service_reply) {
            print_stderr("no such service\n");
            return 1;
        } else if (msg.type == servctl_type::service_already_running_reply) {
            print_stderr("service already running\n");
            return 1;
        } else if (msg.type == servctl_type::service_failed_reply) {
            print_stderr("service failed to start\n");
            return 1;
        } else if (msg.type != servctl_type::start_reply) {
            print_stderr("received unexpected reply type\n");
            return 1;
        }
    }

    print("{} restarted.\n", sv);

    return 0;
}

static const string_view HELP_MESSAGE = R"(Usage: serv <command>

Commands:
  list              list all services
  query <SERVICE>   show more details about a service
  start <SERVICE>   start a service
  stop <SERVICE>    stop a service
  restart <SERVICE> restart a service
)";

int main(int argc, char** argv) {
    if (argc < 2) {
        print_stderr("{}", HELP_MESSAGE);
        return 1;
    }

    if (!strcmp(argv[1], "list"))
        return list_services();
    else if (!strcmp(argv[1], "query")) {
        if (argc < 3 || argv[2][0] == 0) {
            print_stderr("{}", HELP_MESSAGE);
            return 1;
        }

        return query_service(argv[2]);
    } else if (!strcmp(argv[1], "start")) {
        if (argc < 3 || argv[2][0] == 0) {
            print_stderr("{}", HELP_MESSAGE);
            return 1;
        }

        return start_service(argv[2]);
    } else if (!strcmp(argv[1], "stop")) {
        if (argc < 3 || argv[2][0] == 0) {
            print_stderr("{}", HELP_MESSAGE);
            return 1;
        }

        return stop_service(argv[2]);
    } else if (!strcmp(argv[1], "restart")) {
        if (argc < 3 || argv[2][0] == 0) {
            print_stderr("{}", HELP_MESSAGE);
            return 1;
        }

        return restart_service(argv[2]);
    } else {
        print_stderr("{}", HELP_MESSAGE);
        return 1;
    }
}
