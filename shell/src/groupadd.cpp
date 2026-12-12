// SPDX-License-Identifier: GPL-2.0-only
#include <string_view>
#include <string>
#include <memory>
#include <optional>
#include <charconv>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <grp.h>
#include <getopt.h>

import nt;
import print;
import pagesize;
import secctl;
import unique_fd;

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

static optional<gid_t> add_group(gid_t gid, string_view name) {
    unique_fd sock;
    sockaddr_un un;
    unique_ptr<uint8_t[]> buf;
    uint8_t reply[PAGE_SIZE];

    if (!check_privilege()) {
        print_stderr("must have TCB privilege\n");
        return nullopt;
    }

    un.sun_family = AF_UNIX;
    strcpy(un.sun_path, SECCTL_SOCKET_PATH);

    if (auto fd = socket(AF_UNIX, SOCK_SEQPACKET, 0); fd < 0) {
        print_stderr("socket failed (errno {})\n", errno_to_string_view(*_errno()));
        return nullopt;
    } else
        sock.reset(fd);

    if (connect(sock.get(), (sockaddr*)&un, sizeof(un))) {
        print_stderr("connect failed (errno {})\n", errno_to_string_view(*_errno()));
        return nullopt;
    }

    auto len = offsetof(addgroup_request, buf) + name.size();

    buf.reset(new uint8_t[len]);
    if (!buf) {
        print_stderr("new failed\n");
        return nullopt;
    }

    auto& req = *(addgroup_request*)buf.get();

    req.type = secctl_type::addgroup_request;
    req.gid = gid;
    req.name_len = name.size();

    memcpy(req.buf, name.data(), name.size());

    if (auto ret = send(sock.get(), (char*)&req, (int)len, 0); ret < 0) {
        print_stderr("send failed (errno {})\n", errno_to_string_view(*_errno()));
        return nullopt;
    }

    auto bytes = recv(sock.get(), (char*)reply, sizeof(reply), 0);
    if (bytes < 0) {
        print_stderr("recv failed (errno {})\n", errno_to_string_view(*_errno()));
        return nullopt;
    }

    if ((size_t)bytes < sizeof(secctl_msg)) {
        print_stderr("received {} bytes, expected at least {}\n", bytes,
                     sizeof(secctl_msg));
        return nullopt;
    }

    auto& msg = *(secctl_msg*)reply;

    if (msg.type == secctl_type::error) {
        print_stderr("unspecified error\n");
        return nullopt;
    } else if (msg.type != secctl_type::addgroup_reply) {
        print_stderr("received unexpected reply type\n");
        return nullopt;
    }

    if ((size_t)bytes < sizeof(addgroup_reply)) {
        print_stderr("received {} bytes, expected at least {}\n", bytes,
                     sizeof(addgroup_reply));
        return nullopt;
    }

    auto& msg2 = *(addgroup_reply*)reply;

    return msg2.gid;
}

static const string_view HELP_MESSAGE = R"(Usage: groupadd [options] GROUP

Options:
  -g, --gid GID                 use GID for the new group
  -h, --help                    display this message and exit
)";

int main(int argc, char** argv) {
    const char* groupname = nullptr;
    gid_t gid = 0;

    static const option options[] = {
        { "gid", required_argument, nullptr, 'g' },
        { "help", no_argument, nullptr, 'h' },
        { nullptr, 0, nullptr, 0 }
    };

    while (true) {
        int index;
        auto c = getopt_long(argc, argv, "g:h", options, &index);

        if (c == -1)
            break;

        switch (c) {
            case 'h': {
                print_stderr("{}", HELP_MESSAGE);
                return 1;
            }

            case 'g': {
                auto sv = string_view(optarg);

                auto [ptr, ec] = from_chars(sv.data(), sv.data() + sv.size(),
                                            gid);

                if (ptr != sv.data() + sv.size() || sv.empty()) {
                    print_stderr("invalid value for gid\n");
                    return 1;
                }

                break;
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

    // check group name is unique

    {
        group grp, *grpres;
        char buf[PAGE_SIZE];

        auto ret = getgrnam_r(groupname, &grp, buf, sizeof(buf), &grpres);
        if (ret) {
            print_stderr("getgrnam_r failed while looking up {} (error {})\n",
                         groupname, errno_to_string_view(ret));
            return 1;
        } else if (grpres) {
            print_stderr("group name {} already taken by gid {}\n", groupname,
                         grpres->gr_gid);
            return 1;
        }
    }

    // check gid not already taken

    if (gid != 0) {
        group grp, *grpres;
        char buf[PAGE_SIZE];

        auto ret = getgrgid_r(gid, &grp, buf, sizeof(buf), &grpres);
        if (ret) {
            print_stderr("getgrgid_r failed while looking up gid {} (error {})\n",
                         gid, errno_to_string_view(ret));
            return 1;
        } else if (grpres) {
            print_stderr("gid {} already taken by group {}\n", gid,
                         grpres->gr_name);
            return 1;
        }
    }

    auto ret = add_group(gid, groupname);

    if (!ret.has_value())
        return 1;
    else
        gid = *ret;

    print("Added new group {} with gid {}.\n", groupname, gid);

    return 0;
}
