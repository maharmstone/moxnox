// SPDX-License-Identifier: GPL-2.0-only
#include <string.h>
#include <string_view>
#include <span>
#include <vector>
#include <sys/un.h>
#include <sys/socket.h>
#include <unistd.h>

import print;
import servctl;
import pagesize;
import unique_fd;
import ucrtbase;

#undef errno
import errno;

using namespace std;

static int list_services() {
    unique_fd sock;
    sockaddr_un un;
    list_request req;
    uint8_t reply[PAGE_SIZE];

    un.sun_family = AF_UNIX;
    strcpy(un.sun_path, SERVCTL_SOCKET_PATH);

    if (auto fd = socket(AF_UNIX, SOCK_SEQPACKET, 0); fd < 0) {
        print_stderr("socket failed (errno {})\n", errno_to_string_view(*_errno()));
        return 1;
    } else
        sock.reset(fd);

    if (connect(sock.get(), (sockaddr*)&un, sizeof(un))) {
        print_stderr("connect failed (errno {})\n", errno_to_string_view(*_errno()));
        return 1;
    }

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
        } else if (msg.type != servctl_type::query_reply) {
            print_stderr("received unexpected reply type\n");
            return 1;
        }

        auto& msg2 = *(query_reply*)reply;

        if ((size_t)bytes < offsetof(query_reply, buf)) {
            print_stderr("received {} bytes, expected at least {}\n", bytes,
                         offsetof(query_reply, buf));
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

static const string_view HELP_MESSAGE = R"(Usage: serv <command>

Commands:
  list              list all services
)";

int main(int argc, char** argv) {
    if (argc < 2) {
        print_stderr("{}", HELP_MESSAGE);
        return 1;
    }

    if (!strcmp(argv[1], "list"))
        return list_services();
    else {
        print_stderr("{}", HELP_MESSAGE);
        return 1;
    }
}
