// SPDX-License-Identifier: GPL-2.0-only
#include <string.h>
#include <string_view>
#include <span>
#include <vector>
#include <memory>
#include <optional>
#include <utility>
#include <sys/un.h>
#include <sys/socket.h>
#include <unistd.h>
#include <getopt.h>

import nt;
import print;
import servctl;
import pagesize;
import unique_fd;
import ucrtbase;
import secctl;
import unicode;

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
        } else if (msg.type != servctl_type::query_reply_daemon && msg.type != servctl_type::query_reply_mount) {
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
    auto sv = privilege_to_string_view(priv);

    if (!sv.empty())
        print("{}", sv);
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
    } else if (msg.type != servctl_type::query_reply_daemon && msg.type != servctl_type::query_reply_mount) {
        print_stderr("received unexpected reply type\n");
        return 1;
    }

    auto& base = *(query_reply_base*)reply;

    if ((size_t)bytes < sizeof(query_reply_base)) {
        print_stderr("received {} bytes, expected at least {}\n", bytes,
                     sizeof(query_reply_base));
        return 1;
    }

    print("Name: {}\n", sv);
    print("Status: {}\n", base.status);
    print("Enabled: {}\n", base.enabled ? "true" : "false");

    switch (msg.type) {
        case servctl_type::query_reply_daemon: {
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

            print("Type: daemon\n");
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

            break;
        }

        case servctl_type::query_reply_mount: {
            auto& msg2 = *(query_reply_mount*)reply;

            if ((size_t)bytes < offsetof(query_reply_mount, buf)) {
                print_stderr("received {} bytes, expected at least {}\n", bytes,
                            offsetof(query_reply_mount, buf));
                return 1;
            }

            auto exp_len = offsetof(query_reply_mount, buf) + msg2.block_device_len +
                           msg2.directory_len + msg2.filesystem_len;

            if ((size_t)bytes < exp_len) {
                print_stderr("received {} bytes, expected {}\n", bytes, exp_len);
                return 1;
            }

            auto block_device = string_view(msg2.buf, msg2.block_device_len);
            auto directory = string_view(msg2.buf + msg2.block_device_len, msg2.directory_len);
            auto filesystem = string_view(msg2.buf + msg2.block_device_len + msg2.directory_len,
                                          msg2.filesystem_len);

            print("Type: mount\n");
            print("Block device: {}\n", block_device);
            print("Directory: {}\n", directory);
            print("Filesystem: {}\n", filesystem);

            break;
        }

        default:
            unreachable();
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

static bool add_service_daemon(int sock, string_view name, string_view command,
                               string_view service_stdin, string_view service_stdout,
                               string_view service_stderr, vector<LUID>& privs,
                               bool enabled) {
    unique_ptr<uint8_t[]> buf;
    uint8_t reply[PAGE_SIZE];

    if (command.empty()) {
        print_stderr("command not specified\n");
        return false;
    }

    if (!privs.empty()) { // remove duplicate privileges
        vector<LUID> privs2;

        for (const auto& l : privs) {
            bool found = false;

            for (const auto& l2 : privs2) {
                if (l2 == l) {
                    found = true;
                    break;
                }
            }

            if (!found)
                privs2.push_back(l);
        }

        swap(privs2, privs);
    }

    size_t len = offsetof(add_request_daemon, buf) + name.size() + command.size() +
                 service_stdin.size() + service_stdout.size() + service_stderr.size() +
                 (privs.size() * sizeof(LUID));

    buf.reset(new uint8_t[len]);
    if (!buf) {
        print_stderr("new failed\n");
        return false;
    }

    auto& req = *(add_request_daemon*)buf.get();

    req.type = servctl_type::add_request_daemon;
    req.enabled = enabled;
    req.name_len = name.size();
    req.command_len = command.size();
    req.stdin_len = service_stdin.size();
    req.stdout_len = service_stdout.size();
    req.stderr_len = service_stderr.size();
    req.num_privileges = privs.size();

    auto ptr = req.buf;

    memcpy(ptr, name.data(), name.size());
    ptr += name.size();
    memcpy(ptr, command.data(), command.size());
    ptr += command.size();
    memcpy(ptr, service_stdin.data(), service_stdin.size());
    ptr += service_stdin.size();
    memcpy(ptr, service_stdout.data(), service_stdout.size());
    ptr += service_stdout.size();
    memcpy(ptr, service_stderr.data(), service_stderr.size());
    ptr += service_stderr.size();

    memcpy(ptr, privs.data(), privs.size() * sizeof(LUID));

    if (auto ret = send(sock, (char*)&req, (int)len, 0); ret < 0) {
        print_stderr("send failed (errno {})\n", errno_to_string_view(*_errno()));
        return false;
    }

    auto bytes = recv(sock, (char*)reply, sizeof(reply), 0);
    if (bytes < 0) {
        print_stderr("recv failed (errno {})\n", errno_to_string_view(*_errno()));
        return false;
    }

    if ((size_t)bytes < sizeof(servctl_msg)) {
        print_stderr("received {} bytes, expected at least {}\n", bytes,
                    sizeof(servctl_msg));
        return false;
    }

    auto& msg = *(servctl_msg*)reply;

    if (msg.type == servctl_type::error) {
        print_stderr("unspecified error\n");
        return false;
    } else if (msg.type != servctl_type::add_reply) {
        print_stderr("received unexpected reply type\n");
        return false;
    }

    return true;
}

static bool add_service_mount(int sock, string_view name, string_view block_device,
                              string_view directory, string_view filesystem,
                              bool enabled) {
    unique_ptr<uint8_t[]> buf;
    uint8_t reply[PAGE_SIZE];

    if (block_device.empty()) {
        print_stderr("block device not specified\n");
        return false;
    }

    if (directory.empty()) {
        print_stderr("directory not specified\n");
        return false;
    }

    if (filesystem.empty()) {
        print_stderr("filesystem not specified\n");
        return false;
    }

    {
        HANDLE h;
        UNICODE_STRING us;
        OBJECT_ATTRIBUTES oa;
        IO_STATUS_BLOCK iosb;
        nt_status status;
        unique_ptr<char16_t[]> buf;

        auto len = utf8_to_utf16_len(directory);

        buf.reset(new char16_t[len]);
        if (!buf)
            return false;

        utf8_to_utf16(span(buf.get(), len), directory);

        memset(&oa, 0, sizeof(oa));
        oa.Length = sizeof(oa);
        oa.ObjectName = &us;

        us.Length = us.MaximumLength = (uint16_t)(len * sizeof(char16_t));
        us.Buffer = buf.get();

        status = NtCreateFile(&h, 0, &oa, &iosb, nullptr, 0, 0, FILE_OPEN,
                              FILE_DIRECTORY_FILE, nullptr, 0);
        if (!success(status)) {
            print_stderr("NtCreateFile returned {} for {}\n", status,
                         directory);
            return false;
        }

        NtClose(h);
    }

    size_t len = offsetof(add_request_mount, buf) + name.size() +
                 block_device.size() + directory.size() + filesystem.size();

    buf.reset(new uint8_t[len]);
    if (!buf) {
        print_stderr("new failed\n");
        return false;
    }

    auto& req = *(add_request_mount*)buf.get();

    req.type = servctl_type::add_request_mount;
    req.enabled = enabled;
    req.name_len = name.size();
    req.block_device_len = block_device.size();
    req.directory_len = directory.size();
    req.filesystem_len = filesystem.size();

    auto ptr = req.buf;

    memcpy(ptr, name.data(), name.size());
    ptr += name.size();
    memcpy(ptr, block_device.data(), block_device.size());
    ptr += block_device.size();
    memcpy(ptr, directory.data(), directory.size());
    ptr += directory.size();
    memcpy(ptr, filesystem.data(), filesystem.size());

    if (auto ret = send(sock, (char*)&req, (int)len, 0); ret < 0) {
        print_stderr("send failed (errno {})\n", errno_to_string_view(*_errno()));
        return false;
    }

    auto bytes = recv(sock, (char*)reply, sizeof(reply), 0);
    if (bytes < 0) {
        print_stderr("recv failed (errno {})\n", errno_to_string_view(*_errno()));
        return false;
    }

    if ((size_t)bytes < sizeof(servctl_msg)) {
        print_stderr("received {} bytes, expected at least {}\n", bytes,
                    sizeof(servctl_msg));
        return false;
    }

    auto& msg = *(servctl_msg*)reply;

    if (msg.type == servctl_type::error) {
        print_stderr("unspecified error\n");
        return false;
    } else if (msg.type != servctl_type::add_reply) {
        print_stderr("received unexpected reply type\n");
        return false;
    }

    return true;
}

static int add_service(int argc, char** argv) {
    static const string_view ADD_HELP = R"(Usage serv add [options] <SERVICE>

Options:
  -t, --type                  type (daemon, mount)
  -e, --enabled               run by default on startup
  -d, --disabled              do not run by default on startup
  -h, --help                  print this help message

For daemons:
  -c, --command               command line
  -i, --stdin                 stdin device
  -o, --stdout                stdout device
  -r, --stderr                stderr device
  -p, --privilege             add privilege to service token

For mounts:
  -b, --block-device          block device to mount
  -m, --directory             directory for the mount point
  -f, --filesystem            filesystem type
)";

    static const option options[] = {
        { "type", required_argument, nullptr, 't' },
        { "command", required_argument, nullptr, 'c' },
        { "enabled", no_argument, nullptr, 'e' },
        { "disabled", no_argument, nullptr, 'd' },
        { "stdin", required_argument, nullptr, 'i' },
        { "stdout", required_argument, nullptr, 'o' },
        { "stderr", required_argument, nullptr, 'r' },
        { "privilege", required_argument, nullptr, 'p' },
        { "help", no_argument, nullptr, 'h' },
        { "block-device", required_argument, nullptr, 'b' },
        { "directory", required_argument, nullptr, 'm' },
        { "filesystem", required_argument, nullptr, 'f' },
        { nullptr, 0, nullptr, 0 }
    };

    unique_ptr<uint8_t[]> buf;
    optional<bool> enabled;
    string name, type, command, service_stdin, service_stdout, service_stderr;
    string block_device, directory, filesystem;
    vector<LUID> privs;
    uint8_t reply[PAGE_SIZE];

    while (true) {
        int index;
        auto c = getopt_long(argc, argv, "t:c:edi:o:r:p:hb:m:f:", options, &index);

        if (c == -1)
            break;

        switch (c) {
            case 'h': {
                print_stderr("{}", ADD_HELP);
                return 1;
            }

            case 't':
                type = optarg;
                break;

            case 'c':
                command = optarg;
                break;

            case 'e':
                if (enabled.has_value() && !enabled.value()) {
                    print_stderr("cannot specify both --enabled and --disabled\n");
                    return 1;
                }

                enabled = true;
                break;

            case 'd':
                if (enabled.has_value() && enabled.value()) {
                    print_stderr("cannot specify both --enabled and --disabled\n");
                    return 1;
                }

                enabled = false;
                break;

            case 'i':
                service_stdin = optarg;
                break;

            case 'o':
                service_stdout = optarg;
                break;

            case 'r':
                service_stderr = optarg;
                break;

            case 'p': {
                auto luid = lookup_privilege(optarg);

                if (!luid.has_value()) {
                    print_stderr("unknown privilege \"{}\"\n", optarg);
                    return 1;
                }

                privs.push_back(luid.value());

                break;
            }

            // FIXME - b, m, f

            case 'b':
                block_device = optarg;
                break;

            case 'm':
                directory = optarg;
                break;

            case 'f':
                filesystem = optarg;
                break;

            case '?':
                return 1;
        }
    }

    if (optind != argc)
        name = argv[optind];

    if (name.empty()) {
        print_stderr("{}", ADD_HELP);
        return 1;
    }

    if (type.empty()) {
        print_stderr("service type not specified\n");
        return 1;
    }

    if (type != "daemon" && type != "mount") {
        print_stderr("invalid type \"{}\"\n", type);
        return 1;
    }

    if (!enabled.has_value())
        enabled = true;

    if (!check_privilege()) {
        print_stderr("must have TCB privilege\n");
        return 1;
    }

    auto sock = open_socket();
    if (!sock)
        return 1;

    // check name not duplicate

    {
        size_t len = offsetof(query_request, name) + name.size();

        buf.reset(new uint8_t[len]);
        if (!buf) {
            print_stderr("new failed\n");
            return 1;
        }

        auto& req = *(query_request*)buf.get();

        req.type = servctl_type::query_request;
        memcpy(req.name, name.data(), name.size());

        if (auto ret = send(sock.get(), (char*)&req, (int)len, 0); ret < 0) {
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
        } else if (msg.type == servctl_type::query_reply_daemon || msg.type == servctl_type::query_reply_mount) {
            print_stderr("service already exists\n");
            return 1;
        } else if (msg.type != servctl_type::no_such_service_reply) {
            print_stderr("received unexpected reply type\n");
            return 1;
        }
    }

    if (type == "daemon") {
        if (!add_service_daemon(sock.get(), name, command, service_stdin,
                                service_stdout, service_stderr, privs, *enabled)) {
            return 1;
        }
    } else if (type == "mount") {
        if (!add_service_mount(sock.get(), name, block_device, directory,
                               filesystem, *enabled)) {
            return 1;
        }
    }

    print("Added service {}.\n", name);

    return 0;
}

static int remove_service(const char* name) {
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

    buf.reset(new uint8_t[offsetof(remove_request, name) + sv.size()]);
    if (!buf) {
        print_stderr("new failed\n");
        return 1;
    }

    auto& req = *(remove_request*)buf.get();

    req.type = servctl_type::remove_request;
    memcpy(req.name, sv.data(), sv.size());

    if (auto ret = send(sock.get(), (char*)&req, (int)(offsetof(remove_request, name) + sv.size()), 0); ret < 0) {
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
    } else if (msg.type != servctl_type::remove_reply) {
        print_stderr("received unexpected reply type\n");
        return 1;
    }

    print("Removed service {}.\n", sv);

    return 0;
}

static int enable_service(const char* name, bool enable) {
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

    buf.reset(new uint8_t[offsetof(enable_request, name) + sv.size()]);
    if (!buf) {
        print_stderr("new failed\n");
        return 1;
    }

    auto& req = *(enable_request*)buf.get();

    req.type = servctl_type::enable_request;
    req.enable = enable;

    memcpy(req.name, sv.data(), sv.size());

    if (auto ret = send(sock.get(), (char*)&req, (int)(offsetof(enable_request, name) + sv.size()), 0); ret < 0) {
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
    } else if (msg.type != servctl_type::enable_reply) {
        print_stderr("received unexpected reply type\n");
        return 1;
    }

    if (enable)
        print("Enabled service {}.\n", sv);
    else
        print("Disabled service {}.\n", sv);

    return 0;
}

static const string_view HELP_MESSAGE = R"(Usage: serv <command>

Commands:
  list                        list all services
  query <SERVICE>             show more details about a service
  start <SERVICE>             start a service
  stop <SERVICE>              stop a service
  restart <SERVICE>           restart a service
  add [options] <SERVICE>     add a service
  remove <SERVICE>            remove a service
  enable <SERVICE>            make it so a service runs at startup
  disable <SERVICE>           make it so a service does not run at startup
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
    } else if (!strcmp(argv[1], "add"))
        return add_service(argc - 1, argv + 1);
    else if (!strcmp(argv[1], "remove")) {
        if (argc < 3 || argv[2][0] == 0) {
            print_stderr("{}", HELP_MESSAGE);
            return 1;
        }

        return remove_service(argv[2]);
    } else if (!strcmp(argv[1], "enable")) {
        if (argc < 3 || argv[2][0] == 0) {
            print_stderr("{}", HELP_MESSAGE);
            return 1;
        }

        return enable_service(argv[2], true);
    } else if (!strcmp(argv[1], "disable")) {
        if (argc < 3 || argv[2][0] == 0) {
            print_stderr("{}", HELP_MESSAGE);
            return 1;
        }

        return enable_service(argv[2], false);
    } else {
        print_stderr("{}", HELP_MESSAGE);
        return 1;
    }
}
