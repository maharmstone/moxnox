// SPDX-License-Identifier: GPL-2.0-only
#include <string_view>
#include <string>
#include <memory>
#include <optional>
#include <charconv>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <sys/stat.h>
#include <pwd.h>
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

static optional<uid_t> add_user(uid_t uid, gid_t gid, string_view name, string_view dir,
                                string_view shell) {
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

    auto len = offsetof(adduser_request, buf) + name.size() + dir.size() + shell.size();

    buf.reset(new uint8_t[len]);
    if (!buf) {
        print_stderr("new failed\n");
        return nullopt;
    }

    auto& req = *(adduser_request*)buf.get();

    req.type = secctl_type::adduser_request;
    req.uid = uid;
    req.gid = gid;
    req.name_len = name.size();
    req.dir_len = dir.size();
    req.shell_len = shell.size();

    memcpy(req.buf, name.data(), name.size());
    memcpy(req.buf + name.size(), dir.data(), dir.size());
    memcpy(req.buf + name.size() + dir.size(), shell.data(), shell.size());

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
    } else if (msg.type != secctl_type::adduser_reply) {
        print_stderr("received unexpected reply type\n");
        return nullopt;
    }

    if ((size_t)bytes < sizeof(adduser_reply)) {
        print_stderr("received {} bytes, expected at least {}\n", bytes,
                     sizeof(adduser_reply));
        return nullopt;
    }

    auto& msg2 = *(adduser_reply*)reply;

    return msg2.uid;
}

static const string_view HELP_MESSAGE = R"(Usage: useradd [options] LOGIN

Options:
  -d, --home-dir HOME_DIR       home directory of the new account
  -g, --gid GROUP               name or ID of primary group of the new account
  -m, --create-home             create the user's home directory
  -M, --no-create-home          do not create the user's home directory
  -h, --help                    display this message and exit
  -s, --shell SHELL             login shell of the new account
  -u, --uid UID                 user ID of the new account
)";

int main(int argc, char** argv) {
    const char* username = nullptr;
    uid_t uid = 0;
    optional<gid_t> gid;
    string group_name = "users";
    string home_dir;
    string shell = "/bin/bash.exe";
    bool create_home = true;

    static const option options[] = {
        { "uid", required_argument, nullptr, 'u' },
        { "gid", required_argument, nullptr, 'g' },
        { "home-dir", required_argument, nullptr, 'd' },
        { "help", no_argument, nullptr, 'h' },
        { "create-home", no_argument, nullptr, 'm' },
        { "no-create-home", no_argument, nullptr, 'M' },
        { "shell", required_argument, nullptr, 's' },
        { nullptr, 0, nullptr, 0 }
    };

    while (true) {
        int index;
        auto c = getopt_long(argc, argv, "d:g:hmMs:u:", options, &index);

        if (c == -1)
            break;

        switch (c) {
            case 'h': {
                print_stderr("{}", HELP_MESSAGE);
                return 1;
            }

            case 'u': {
                auto sv = string_view(optarg);

                auto [ptr, ec] = from_chars(sv.data(), sv.data() + sv.size(),
                                            uid);

                if (ptr != sv.data() + sv.size() || sv.empty()) {
                    print_stderr("invalid value for uid\n");
                    return 1;
                }

                break;
            }

            case 'g': {
                auto sv = string_view(optarg);

                bool is_num = true;
                for (auto c : sv) {
                    if (c < '0' || c > '9') {
                        is_num = false;
                        break;
                    }
                }

                if (is_num) {
                    gid_t v;

                    auto [ptr, ec] = from_chars(sv.data(), sv.data() + sv.size(),
                                                v);

                    if (ptr != sv.data() + sv.size()) {
                        print_stderr("invalid value for gid\n");
                        return 1;
                    }

                    gid = v;
                } else
                    group_name.assign(sv);

                break;
            }

            case 'd':
                home_dir = optarg;
                break;

            case 'm':
                create_home = true;
                break;

            case 'M':
                create_home = false;
                break;

            case 's':
                shell = optarg;
                break;

            case '?':
                return 1;
        }
    }

    if (optind != argc)
        username = argv[optind];

    if (!username || username[0] == 0) {
        print_stderr("{}", HELP_MESSAGE);
        return 1;
    }

    // check username is unique

    {
        passwd pwd, *pwdres;
        char buf[PAGE_SIZE];

        auto ret = getpwnam_r(username, &pwd, buf, sizeof(buf), &pwdres);
        if (ret) {
            print_stderr("getpwnam_r failed while looking up {} (error {})\n",
                         username, errno_to_string_view(ret));
            return 1;
        } else if (pwdres) {
            print_stderr("username {} already taken by uid {}\n", username,
                         pwdres->pw_uid);
            return 1;
        }
    }

    // check uid not already taken

    if (uid != 0) {
        passwd pwd, *pwdres;
        char buf[PAGE_SIZE];

        auto ret = getpwuid_r(uid, &pwd, buf, sizeof(buf), &pwdres);
        if (ret) {
            print_stderr("getpwuid_r failed while looking up uid {} (error {})\n",
                         uid, errno_to_string_view(ret));
            return 1;
        } else if (pwdres) {
            print_stderr("uid {} already taken by user {}\n", uid,
                         pwdres->pw_name);
            return 1;
        }
    }

    // validate or resolve gid

    if (!gid.has_value()) {
        group grp, *grpres;
        char buf[PAGE_SIZE];

        auto ret = getgrnam_r(group_name.c_str(), &grp, buf, sizeof(buf),
                              &grpres);
        if (ret) {
            print_stderr("getgrname_r failed while looking up gid for {} group (error {})\n",
                         group_name, errno_to_string_view(ret));
            return 1;
        } else if (!grpres) {
            print_stderr("no gid specified, and {} group not found\n", group_name);
            return 1;
        }

        gid = grpres->gr_gid;
    } else {
        group grp, *grpres;
        char buf[PAGE_SIZE];

        auto ret = getgrgid_r(*gid, &grp, buf, sizeof(buf), &grpres);
        if (ret) {
            print_stderr("getgrgid_r failed while looking up gid {} (error {})\n",
                         *gid, errno_to_string_view(ret));
            return 1;
        } else if (!grpres) {
            print_stderr("group with gid {} not found\n", *gid);
            return 1;
        }
    }

    if (home_dir.empty())
        home_dir = "/home/"s + username;

    auto ret = add_user(uid, *gid, username, home_dir, shell);

    if (!ret.has_value())
        return 1;
    else
        uid = *ret;

    print("Added new user {} with uid {}.\n", username, uid);

    if (create_home) {
        auto ret = mkdir(home_dir.c_str(), 0755);
        if (ret == -1 && *_errno() != EEXIST) {
            print_stderr("mkdir failed for {} (error {})\n", home_dir, *_errno());
            return 1;
        }

        ret = chown(home_dir.c_str(), uid, *gid);
        if (ret == -1) {
            print_stderr("chown failed for {} (error {})\n", home_dir, *_errno());
            return 1;
        }

        // FIXME - copy over skeleton files?
    }

    return 0;
}
