// SPDX-License-Identifier: GPL-2.0-only
#include <sys/socket.h>
#include <sys/un.h>
#include <string.h>
#include <memory>

import nt;
import print;
import servctl;
import unique_fd;
import ucrtbase;
import pagesize;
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
        if (privs.Privileges[i].Luid == shutdown_privilege)
            return true;
    }

    return false;
}

int main() {
    halt_request req;
    uint8_t reply[PAGE_SIZE];

    if (!check_privilege()) {
        print_stderr("must have shutdown privilege\n");
        return 1;
    }

    print("Shutting down...\n");

    auto sock = open_socket();
    if (!sock)
        return 1;

    req.type = servctl_type::halt_request;

    if (auto ret = send(sock.get(), (char*)&req, (int)sizeof(req), 0); ret < 0) {
        print_stderr("send failed (errno {})\n", errno_to_string_view(*_errno()));
        return 1;
    }

    // shouldn't return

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
    } else {
        print_stderr("received unexpected reply type\n");
        return 1;
    }

    return 0;
}
