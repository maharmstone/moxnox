#include <sys/types.h>
#include <sys/un.h>
#include <stdio.h>
#include <string.h>
#include <string_view>
#include <memory>

import nt;
import secctl;
import print;
import unique_handle;
import unique_fd;
import moxnox_ioctls;
import pagesize;
import ucrtbase;

#undef errno
import errno;

using namespace std;

static unique_handle get_login_token(uid_t uid, string_view password) {
    unique_fd sock;
    sockaddr_un un;
    unique_ptr<uint8_t[]> buf;
    uint8_t reply[PAGE_SIZE];
    MOXNOX_SOCKET_RECVMSG p;
    iovec vec;
    size_t bytes, num_handles;
    HANDLE token;
    IO_STATUS_BLOCK iosb;
    nt_status status;
    unique_handle ret;

    un.sun_family = AF_UNIX;
    strcpy(un.sun_path, SECCTL_SOCKET_PATH);

    if (auto fd = socket(AF_UNIX, SOCK_SEQPACKET, 0); fd < 0) {
        print_stderr("socket failed (errno {})\n", errno_to_string_view(*_errno()));
        return {};
    } else
        sock.reset(fd);

    if (connect(sock.get(), (sockaddr*)&un, sizeof(un))) {
        print_stderr("connect failed (errno {})\n", errno_to_string_view(*_errno()));
        return {};
    }

    buf.reset(new uint8_t[offsetof(login_request, password) + password.size()]);
    if (!buf) {
        print_stderr("new failed\n");
        return {};
    }

    auto& req = *(login_request*)buf.get();

    req.type = secctl_type::login_request;
    req.uid = uid;
    memcpy(req.password, password.data(), password.size());

    if (auto ret = send(sock.get(), (char*)&req, (int)(offsetof(login_request, password) + password.size()), 0); ret < 0) {
        print_stderr("send failed (errno {})\n", errno_to_string_view(*_errno()));
        return {};
    }

    vec.iov_base = reply;
    vec.iov_len = sizeof(reply);

    num_handles = 1;

    p.vec = &vec;
    p.vec_count = 1;
    p.flags = 0;
    p.from = nullptr;
    p.fromlen = nullptr;
    p.recv_bytes = &bytes;
    p.num_handles = &num_handles;
    p.handles = &token;

    auto sockh = _get_osfhandle(sock.get());
    if (sockh == -1) {
        print_stderr("failed to get HANDLE for socket\n");
        return {};
    }

    while (true) {
        status = NtDeviceIoControlFile((HANDLE)sockh, 0, nullptr, nullptr, &iosb,
                                       IOCTL_MOXNOX_SOCKET_RECVMSG, &p,
                                       sizeof(MOXNOX_SOCKET_RECVMSG), nullptr, 0);
        if ((status == nt_status::USER_APC && bytes == 0) || status == nt_status::ALERTED)
            continue;
        else if (!success(status)) {
            print_stderr("IOCTL_MOXNOX_SOCKET_RECVMSG returned {}\n", status);
            return {};
        }

        break;
    }

    if (bytes < sizeof(secctl_msg)) {
        print_stderr("received {} bytes, expected at least {}\n", bytes,
                     sizeof(secctl_msg));
        return {};
    }

    auto& msg = *(secctl_msg*)reply;

    if (num_handles > 0)
        ret = unique_handle{token};

    switch (msg.type) {
        using enum secctl_type;

        case error:
            print_stderr("Unspecified error.\n");
            return {};

        case login_reply_incorrect_password:
            return {};

        case login_reply_success:
            if (num_handles == 0) {
                print_stderr("login succeeded but failed to provide token HANDLE\n");
                return {};
            }

            return ret;

        default:
            print_stderr("Unhandled message type.\n");
            return {};
    }
}

extern "C"
bool moxnox_check_password(uid_t user, const char* password) {
    if (!password)
        return false;

    auto token = get_login_token(user, password);

    if (!token)
        return false;

    return true;
}
