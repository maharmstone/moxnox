module;

#include <unistd.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <sys/stat.h>
#include <string.h>
#include <fcntl.h>
#include <poll.h>
#include <vector>

module init;

import nt;
import print;
import unique_fd;
import pagesize;

#undef errno
import errno;

using namespace std;

static const char SOCKET_PATH[] = "/run/secctl";

unsigned int security_thread(void*) {
    unique_fd file, sock;
    sockaddr_un name;
    vector<pollfd> pfds;

    if (auto ret = mkdir("/run", 0755); ret == -1) {
        if (*_errno() != EEXIST) {
            print_stderr("mkdir returned {} for /run (errno {})\n", ret,
                         errno_to_string_view(*_errno()));
            NtSetEvent(security_thread_started_event.get(), nullptr);
            return 1;
        }
    }

    if (auto fd = socket(AF_UNIX, SOCK_SEQPACKET, 0); fd < 0) {
        print_stderr("socket returned {} (errno {})\n", fd,
                     errno_to_string_view(*_errno()));
        NtSetEvent(security_thread_started_event.get(), nullptr);
        return 1;
    } else
        sock.reset(fd);

    auto flags = fcntl(sock.get(), F_GETFL);
    if (flags == -1) {
        print_stderr("fcntl returned {} (errno {})\n", flags,
                     errno_to_string_view(*_errno()));
        NtSetEvent(security_thread_started_event.get(), nullptr);
        return 1;
    }

    if (auto ret = fcntl(sock.get(), F_SETFL, flags | O_NONBLOCK); ret == -1) {
        print_stderr("fcntl returned {} (errno {})\n", ret,
                     errno_to_string_view(*_errno()));
        NtSetEvent(security_thread_started_event.get(), nullptr);
        return 1;
    }

    unlink(SOCKET_PATH);

    name.sun_family = AF_UNIX;
    strcpy(name.sun_path, SOCKET_PATH);

    if (auto ret = bind(sock.get(), (sockaddr*)&name, sizeof(name))) {
        print_stderr("bind returned {} (errno {})\n", ret,
                     errno_to_string_view(*_errno()));
        NtSetEvent(security_thread_started_event.get(), nullptr);
        return 1;
    }

    if (auto ret = listen(sock.get(), 5)) {
        print_stderr("listen returned {} (errno {})\n", ret,
                     errno_to_string_view(*_errno()));
        NtSetEvent(security_thread_started_event.get(), nullptr);
        return 1;
    }

    NtSetEvent(security_thread_started_event.get(), nullptr);

    vector<unique_fd> fds;

    pfds.emplace_back();
    pfds.back().fd = sock.get();
    pfds.back().events = POLLIN;

    while (true) {
        auto ret = poll(pfds.data(), pfds.size(), -1);
        if (ret == -1) {
            print_stderr("poll returned {} (errno {})\n", ret,
                         errno_to_string_view(*_errno()));
            return 1;
        }

        if (pfds[0].revents & POLLIN) {
            auto fd = accept4(sock.get(), nullptr, nullptr, SOCK_NONBLOCK);
            if (fd == -1) {
                print_stderr("accept4 returned {} (errno {})\n", fd,
                             errno_to_string_view(*_errno()));
                continue;
            }

            fds.emplace_back(fd);

            pfds.emplace_back();
            pfds.back().fd = fd;
            pfds.back().events = POLLIN;
        }

        for (size_t i = 1; i < pfds.size(); i++) {
            if (pfds[i].revents & POLLIN) {
                while (true) {
                    char buf[PAGE_SIZE];

                    auto ret = recv(fds[i - 1].get(), buf, sizeof(buf), 0);
                    if (ret == -1) {
                        if (*_errno() == EAGAIN)
                            break;

                        print_stderr("recv failed (errno {})\n",
                                     errno_to_string_view(*_errno()));

                        pfds[i].revents |= POLLHUP; // so we drop the FD
                        break;
                    } else if (ret == 0)
                        break;

                    // FIXME - process message
                }
            }

            if (pfds[i].revents & POLLHUP) {
                pfds.erase(pfds.begin() + i);
                fds.erase(fds.begin() + i - 1);
                break;
            }
        }
    }

    return 0;
}
