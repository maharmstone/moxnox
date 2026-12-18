module;

#include <string_view>
#include <map>
#include <utility>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>

module init;

import print;
import evdev;
import servctl;
import pagesize;
import unique_fd;
import ucrtbase;

#undef errno
import errno;

using namespace std;

struct keyboard_ctx {
    bool left_ctrl = false;
    bool right_ctrl = false;
    bool left_alt = false;
    bool right_alt = false;
};

static map<unsigned int, keyboard_ctx> keyboards;

static unique_fd open_servctl_socket() {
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

static void handle_ctrl_alt_delete() {
    reboot_request req;
    uint8_t reply[PAGE_SIZE];

    auto sock = open_servctl_socket();
    if (!sock)
        return;

    req.type = servctl_type::reboot_request;

    if (auto ret = send(sock.get(), (char*)&req, (int)sizeof(req), 0); ret < 0) {
        print_stderr("send failed (errno {})\n", errno_to_string_view(*_errno()));
        return;
    }

    // shouldn't return

    auto bytes = recv(sock.get(), (char*)reply, sizeof(reply), 0);
    if (bytes < 0) {
        print_stderr("recv failed (errno {})\n", errno_to_string_view(*_errno()));
        return;
    }

    if ((size_t)bytes < sizeof(servctl_msg)) {
        print_stderr("received {} bytes, expected at least {}\n", bytes,
                     sizeof(servctl_msg));
        return;
    }

    auto& msg = *(servctl_msg*)reply;

    if (msg.type == servctl_type::error)
        print_stderr("unspecified error\n");
    else
        print_stderr("received unexpected reply type\n");
}

static void handle_power_button() {
    halt_request req;
    uint8_t reply[PAGE_SIZE];

    auto sock = open_servctl_socket();
    if (!sock)
        return;

    req.type = servctl_type::halt_request;

    if (auto ret = send(sock.get(), (char*)&req, (int)sizeof(req), 0); ret < 0) {
        print_stderr("send failed (errno {})\n", errno_to_string_view(*_errno()));
        return;
    }

    // shouldn't return

    auto bytes = recv(sock.get(), (char*)reply, sizeof(reply), 0);
    if (bytes < 0) {
        print_stderr("recv failed (errno {})\n", errno_to_string_view(*_errno()));
        return;
    }

    if ((size_t)bytes < sizeof(servctl_msg)) {
        print_stderr("received {} bytes, expected at least {}\n", bytes,
                     sizeof(servctl_msg));
        return;
    }

    auto& msg = *(servctl_msg*)reply;

    if (msg.type == servctl_type::error)
        print_stderr("unspecified error\n");
    else
        print_stderr("received unexpected reply type\n");
}

unsigned int keyboard_thread(void*) {
    nt_status status;
    OBJECT_ATTRIBUTES oa;
    UNICODE_STRING us;
    IO_STATUS_BLOCK iosb;
    unique_handle keyboard_pipe;

    static constexpr u16string_view keyboard_pipe_fn = u"/dev/keyboard";

    memset(&oa, 0, sizeof(oa));
    oa.Length = sizeof(oa);
    oa.ObjectName = &us;

    us.Length = us.MaximumLength = keyboard_pipe_fn.size() * sizeof(char16_t);
    us.Buffer = (char16_t*)keyboard_pipe_fn.data();

    {
        HANDLE h;

        status = NtOpenFile(&h, FILE_READ_DATA | SYNCHRONIZE, &oa, &iosb,
                            FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                            0);
        if (!success(status)) {
            print_stderr("NtOpenFile returned {} for {}\n", status, keyboard_pipe_fn);
            return 1;
        }

        keyboard_pipe.reset(h);
    }

    while (true) {
        input_event_with_id ev;

        status = NtReadFile(keyboard_pipe.get(), 0, nullptr, nullptr,
                            &iosb, &ev, sizeof(ev), nullptr, nullptr);

        if (status == nt_status::USER_APC || status == nt_status::ALERTED)
            continue;
        else if (!success(status)) {
            print_stderr("NtReadFile returned {}\n", status);
            return 1;
        }

        if (ev.ev.type != evdev_type::EV_KEY)
            continue;

        auto key = (evdev_key_code)ev.ev.code;

        switch (key) {
            case evdev_key_code::KEY_LEFTCTRL:
            case evdev_key_code::KEY_RIGHTCTRL:
            case evdev_key_code::KEY_LEFTALT:
            case evdev_key_code::KEY_RIGHTALT: {
                auto& kbd = keyboards[ev.id];

                switch (key) {
                    case evdev_key_code::KEY_LEFTCTRL:
                        kbd.left_ctrl = ev.ev.value != 0;
                    break;

                    case evdev_key_code::KEY_RIGHTCTRL:
                        kbd.right_ctrl = ev.ev.value != 0;
                    break;

                    case evdev_key_code::KEY_LEFTALT:
                        kbd.left_alt = ev.ev.value != 0;
                    break;

                    case evdev_key_code::KEY_RIGHTALT:
                        kbd.right_alt = ev.ev.value != 0;
                    break;

                    default:
                        unreachable();
                }

                break;
            }

            case evdev_key_code::KEY_DELETE: {
                if (ev.ev.value != 1)
                    break;

                auto it = keyboards.find(ev.id);

                if (it == keyboards.end())
                    break;

                auto& kbd = it->second;

                if ((kbd.left_ctrl || kbd.right_ctrl) && (kbd.left_alt || kbd.right_alt))
                    handle_ctrl_alt_delete();

                break;
            }

            case evdev_key_code::KEY_POWER: {
                if (ev.ev.value != 1)
                    break;

                handle_power_button();
                break;
            }

            default:
                break;
        }
    }

    return 0;
}
