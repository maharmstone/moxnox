// SPDX-License-Identifier: GPL-2.0-only
#include <string_view>
#include <memory>
#include <span>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <termios.h>
#include <getopt.h>
#include <pwd.h>

import nt;
import print;
import pagesize;
import secctl;
import unique_fd;
import moxnox_ioctls;
import ucrtbase;

#undef errno
import errno;

using namespace std;

static bool change_password(string_view old_pass, string_view new_pass) {
    unique_fd sock;
    sockaddr_un un;
    unique_ptr<uint8_t[]> buf;
    uint8_t reply[PAGE_SIZE];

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

    buf.reset(new uint8_t[offsetof(change_password_request, buf) + old_pass.size() + new_pass.size()]);
    if (!buf) {
        print_stderr("new failed\n");
        return false;
    }

    auto& req = *(change_password_request*)buf.get();

    req.type = secctl_type::change_password_request;
    req.old_len = old_pass.size();
    req.new_len = new_pass.size();

    memcpy(req.buf, old_pass.data(), old_pass.size());
    memcpy(req.buf + old_pass.size(), new_pass.data(), new_pass.size());

    if (auto ret = send(sock.get(), (char*)&req, (int)(offsetof(change_password_request, buf) + old_pass.size() + new_pass.size()), 0); ret < 0) {
        print_stderr("send failed (errno {})\n", errno_to_string_view(*_errno()));
        return false;
    }

    auto bytes = recv(sock.get(), (char*)reply, (int)sizeof(reply), 0);

    if (bytes < 0) {
        print_stderr("recv failed (errno {})\n", errno_to_string_view(*_errno()));
        return false;
    }

    if (bytes < (int)sizeof(secctl_msg)) {
        print_stderr("received {} bytes, expected at least {}\n", bytes,
                     sizeof(secctl_msg));
        return false;
    }

    auto& msg = *(secctl_msg*)reply;

    switch (msg.type) {
        using enum secctl_type;

        case error:
            print_stderr("Unspecified error.\n");
            return false;

        case change_password_reply_incorrect_password:
            print_stderr("Incorrect password.\n");
            return false;

        case change_password_reply_success:
            return true;

        default:
            print_stderr("Unhandled message type.\n");
            return false;
    }
}

static bool change_others_password(uid_t uid, string_view new_pass) {
    unique_fd sock;
    sockaddr_un un;
    unique_ptr<uint8_t[]> buf;
    uint8_t reply[PAGE_SIZE];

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

    buf.reset(new uint8_t[offsetof(change_others_password_request, buf) + new_pass.size()]);
    if (!buf) {
        print_stderr("new failed\n");
        return false;
    }

    auto& req = *(change_others_password_request*)buf.get();

    req.type = secctl_type::change_others_password_request;
    req.uid = uid;
    req.len = new_pass.size();

    memcpy(req.buf, new_pass.data(), new_pass.size());

    if (auto ret = send(sock.get(), (char*)&req, (int)(offsetof(change_others_password_request, buf) + new_pass.size()), 0); ret < 0) {
        print_stderr("send failed (errno {})\n", errno_to_string_view(*_errno()));
        return false;
    }

    auto bytes = recv(sock.get(), (char*)reply, (int)sizeof(reply), 0);

    if (bytes < 0) {
        print_stderr("recv failed (errno {})\n", errno_to_string_view(*_errno()));
        return false;
    }

    if (bytes < (int)sizeof(secctl_msg)) {
        print_stderr("received {} bytes, expected at least {}\n", bytes,
                     sizeof(secctl_msg));
        return false;
    }

    auto& msg = *(secctl_msg*)reply;

    switch (msg.type) {
        using enum secctl_type;

        case error:
            print_stderr("Unspecified error.\n");
            return false;

        case change_password_reply_success:
            return true;

        default:
            print_stderr("Unhandled message type.\n");
            return false;
    }
}

static void enable_echoing(bool enable) {
    auto& peb = *NtCurrentTeb()->ProcessEnvironmentBlock;
    IO_STATUS_BLOCK iosb;
    termios term;
    nt_status status;

    status = NtDeviceIoControlFile(peb.ProcessParameters->StandardInput, 0,
                                   nullptr, nullptr, &iosb,
                                   IOCTL_MOXNOX_PTY_TCGETATTR, nullptr, 0,
                                   &term, sizeof(term));
    if (!success(status)) {
        print_stderr("IOCTL_MOXNOX_PTY_TCGETATTR returned {}\n", status);
        return;
    }

    if (enable)
        term.c_lflag |= ECHO;
    else
        term.c_lflag &= ~((tcflag_t)ECHO);

    status = NtDeviceIoControlFile(peb.ProcessParameters->StandardInput, 0,
                                   nullptr, nullptr, &iosb,
                                   IOCTL_MOXNOX_PTY_TCSETATTR, &term,
                                   sizeof(term), nullptr, 0);
    if (!success(status)) {
        print_stderr("IOCTL_MOXNOX_PTY_TCSETATTR returned {}\n", status);
        return;
    }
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

static const string_view HELP_MESSAGE = R"(Usage: passwd [options] [LOGIN]

Options:
  -h, --help                    display this message and exit
)";

int main(int argc, char** argv) {
    char old_pass[256], new_pass1[256], new_pass2[256];
    string_view old_pass_sv, new_pass1_sv, new_pass2_sv;
    bool has_tcb_privilege = check_privilege();
    uid_t uid;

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

    if (optind != argc) {
        passwd pwd, *pwdres;
        char buf[PAGE_SIZE];
        const char* username = argv[optind];

        auto ret = getpwnam_r(username, &pwd, buf, sizeof(buf), &pwdres);
        if (ret) {
            print_stderr("getpwnam_r failed while looking up {} (error {})\n",
                         username, errno_to_string_view(ret));
            return 1;
        } else if (!pwdres) {
            print_stderr("username {} not found\n", username);
            return 1;
        }

        uid = pwdres->pw_uid;

        if (!has_tcb_privilege && uid != geteuid()) {
            print_stderr("must have TCB privilege in order to change another's password\n");
            return 1;
        }
    } else if (has_tcb_privilege)
        uid = geteuid();

    auto solicit = [](span<char> sp, string_view& sv) -> bool {
        auto& peb = *NtCurrentTeb()->ProcessEnvironmentBlock;
        auto ptr = sp.data();
        size_t bytes = 0;
        IO_STATUS_BLOCK iosb;

        while (!sp.empty()) {
            auto status = NtReadFile(peb.ProcessParameters->StandardInput, 0,
                                    nullptr, nullptr, &iosb, sp.data(),
                                    (uint32_t)sp.size(), nullptr, nullptr);
            if (status == nt_status::ALERTED)
                continue;
            else if (!success(status)) {
                print_stderr("NtReadFile returned {}\n", status);
                return false;
            }

            if (iosb.Information == 0)
                return false;

            bytes += iosb.Information;

            if (iosb.Information >= sp.size())
                return false;

            bool nl = false;
            for (size_t i = 0; i < iosb.Information; i++) {
                if (sp[i] == '\n') {
                    nl = true;
                    bytes -= iosb.Information;
                    bytes += i;
                    break;
                }
            }

            if (nl)
                break;

            sp = span(sp.data() + iosb.Information, sp.size() - iosb.Information);
        }

        sv = string_view(ptr, bytes);

        return true;
    };

    // FIXME - re-enable echoing on signal

    enable_echoing(false);

    if (!has_tcb_privilege) {
        print("Old password: ");

        if (!solicit(span(old_pass, sizeof(old_pass)), old_pass_sv)) {
            enable_echoing(true);
            return 1;
        }

        print("\n");
    }

    print("New password: ");

    if (!solicit(span(new_pass1, sizeof(new_pass1)), new_pass1_sv)) {
        enable_echoing(true);
        return 1;
    }

    print("\nNew password (again): ");

    if (!solicit(span(new_pass2, sizeof(new_pass2)), new_pass2_sv)) {
        enable_echoing(true);
        return 1;
    }

    print("\n");
    enable_echoing(true);

    if (new_pass1_sv != new_pass2_sv) {
        print_stderr("New passwords do not match.\n");
        return 1;
    }

    if (has_tcb_privilege) {
        if (!change_others_password(uid, new_pass1_sv))
            return 1;
    } else {
        if (!change_password(old_pass_sv, new_pass1_sv))
            return 1;
    }

    print("Password changed successfully.\n");

    return 0;
}
