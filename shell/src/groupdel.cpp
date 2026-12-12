// SPDX-License-Identifier: GPL-2.0-only
#include <string_view>
#include <memory>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <grp.h>
#include <pwd.h>
#include <getopt.h>

import nt;
import print;
import pagesize;
import secctl;
import unique_fd;
import ucrtbase;

#undef errno
import errno;

using namespace std;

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

static bool del_group(gid_t gid) {
    unique_fd sock;
    sockaddr_un un;
    delgroup_request req;
    uint8_t reply[PAGE_SIZE];

    if (!check_privilege()) {
        print_stderr("must have TCB privilege\n");
        return false;
    }

    un.sun_family = AF_UNIX;
    strcpy(un.sun_path, SECCTL_SOCKET_PATH);

    if (auto fd = socket(AF_UNIX, SOCK_SEQPACKET, 0); fd < 0) {
        print_stderr("socket failed (errno {})\n", errno_to_string_view(*_errno()));
        return false;
    } else
        sock.reset(fd);

    if (connect(sock.get(), (sockaddr*)&un, sizeof(un))) {
        print_stderr("connect failed (errno {})\n", errno_to_string_view(*_errno()));
        return false;
    }

    req.type = secctl_type::delgroup_request;
    req.gid = gid;

    if (auto ret = send(sock.get(), (char*)&req, (int)sizeof(req), 0); ret < 0) {
        print_stderr("send failed (errno {})\n", errno_to_string_view(*_errno()));
        return false;
    }

    auto bytes = recv(sock.get(), (char*)reply, sizeof(reply), 0);
    if (bytes < 0) {
        print_stderr("recv failed (errno {})\n", errno_to_string_view(*_errno()));
        return false;
    }

    if ((size_t)bytes < sizeof(secctl_msg)) {
        print_stderr("received {} bytes, expected at least {}\n", bytes,
                     sizeof(secctl_msg));
        return false;
    }

    auto& msg = *(secctl_msg*)reply;

    if (msg.type == secctl_type::error) {
        print_stderr("unspecified error\n");
        return false;
    } else if (msg.type != secctl_type::delgroup_reply) {
        print_stderr("received unexpected reply type\n");
        return false;
    }

    if ((size_t)bytes < sizeof(delgroup_reply)) {
        print_stderr("received {} bytes, expected at least {}\n", bytes,
                     sizeof(delgroup_reply));
        return false;
    }

    return true;
}

static const string_view HELP_MESSAGE = R"(Usage: groupdel GROUP

Options:
  -h, --help                    display this message and exit
)";

int main(int argc, char** argv) {
    const char* groupname = nullptr;
    group grp, *grpres;
    char buf[PAGE_SIZE];

    static const option options[] = {
        { "help", no_argument, nullptr, 'h' },
        { nullptr, 0, nullptr, 0 }
    };

    while (true) {
        int index;
        auto c = getopt_long(argc, argv, "h", options, &index);

        if (c == -1)
            break;

        switch (c) {
            case 'h': {
                print_stderr("{}", HELP_MESSAGE);
                return 1;
            }

            case '?':
                return 1;
        }
    }

    if (optind != argc)
        groupname = argv[optind];

    if (!groupname || groupname[0] == 0) {
        print_stderr("{}", HELP_MESSAGE);
        return 1;
    }

    auto ret = getgrnam_r(groupname, &grp, buf, sizeof(buf), &grpres);
    if (ret) {
        print_stderr("getgrnam_r failed while looking up {} (error {})\n",
                     groupname, errno_to_string_view(ret));
        return 1;
    } else if (!grpres) {
        print_stderr("group {} not found\n", groupname);
        return 1;
    }

    // check primary groups

    auto ptr = grpres->gr_mem;
    while (*ptr) {
        passwd pwd, *pwdres;
        char buf2[PAGE_SIZE];

        auto ret = getpwnam_r(*ptr, &pwd, buf2, sizeof(buf2), &pwdres);
        if (ret) {
            print_stderr("getpwnam_r failed while looking up {} (error {})\n",
                         *ptr, errno_to_string_view(ret));
            return 1;
        } else if (!pwdres) {
            print_stderr("user {} not found\n", *ptr);
            return 1;
        }

        if (pwdres->pw_gid == grpres->gr_gid) {
            print_stderr("Cannot delete group {} as it is the primary group of {}.\n",
                         groupname, pwdres->pw_name);
            return 1;
        }

        ptr++;
    }

    if (!del_group(grpres->gr_gid))
        return 1;

    print("Removed group {} with gid {}.\n", groupname, grpres->gr_gid);

    return 0;
}
