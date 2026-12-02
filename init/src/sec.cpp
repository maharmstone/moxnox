module;

#include <unistd.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <sys/stat.h>
#include <string.h>
#include <fcntl.h>
#include <poll.h>
#include <vector>
#include <list>
#include <span>
#include <string_view>
#include <memory>

module init;

import nt;
import print;
import unique_fd;
import pagesize;
import secctl;

#undef errno
import errno;

using namespace std;

struct client {
    client(int fd) : fd(fd) { }

    unique_fd fd;
    list<pair<unique_ptr<uint8_t[]>, size_t>> out;
};

static bool send_getpwnam_reply(client& c, uid_t uid, gid_t gid, string_view name,
                                string_view dir, string_view shell) {
    unique_ptr<uint8_t[]> replybuf;

    auto len = offsetof(getpwnam_reply, buf) + name.size() + dir.size() + shell.size();

    replybuf.reset(new uint8_t[len]);
    if (!replybuf)
        return false;

    auto& reply = *(getpwnam_reply*)replybuf.get();

    reply.type = secctl_type::getpwnam_reply;
    reply.uid = uid;
    reply.gid = gid;
    reply.name_len = name.size();
    reply.dir_len = dir.size();
    reply.shell_len = shell.size();

    memcpy(reply.buf, name.data(), name.size());
    memcpy(reply.buf + name.size(), dir.data(), dir.size());
    memcpy(reply.buf + name.size() + dir.size(), shell.data(), shell.size());

    c.out.emplace_back(make_pair(move(replybuf), len));

    return true;
}

static bool handle_getpwnam(client& c, span<const uint8_t> buf) {
    if (buf.size() < offsetof(getpwnam_request, name))
        return false;

    auto& req = *(getpwnam_request*)buf.data();

    if (req.name_len > buf.size() - offsetof(getpwnam_request, name))
        return false;

    auto sv = string_view(req.name, req.name_len);

    auto it = user_lookup.find(sv);

    if (it == user_lookup.end())
        return send_getpwnam_reply(c, 0, 0, "", "", "");

    auto uid = it->second;
    auto& u = users.at(uid);

    return send_getpwnam_reply(c, uid, u.gid, u.name, u.dir, u.shell);
}

static bool send_getpwuid_reply(client& c, gid_t gid, string_view name,
                                string_view dir, string_view shell) {
    unique_ptr<uint8_t[]> replybuf;

    auto len = offsetof(getpwuid_reply, buf) + name.size() + dir.size() + shell.size();

    replybuf.reset(new uint8_t[len]);
    if (!replybuf)
        return false;

    auto& reply = *(getpwuid_reply*)replybuf.get();

    reply.type = secctl_type::getpwuid_reply;
    reply.gid = gid;
    reply.name_len = name.size();
    reply.dir_len = dir.size();
    reply.shell_len = shell.size();

    memcpy(reply.buf, name.data(), name.size());
    memcpy(reply.buf + name.size(), dir.data(), dir.size());
    memcpy(reply.buf + name.size() + dir.size(), shell.data(), shell.size());

    c.out.emplace_back(make_pair(move(replybuf), len));

    return true;
}

static bool handle_getpwuid(client& c, span<const uint8_t> buf) {
    if (buf.size() < sizeof(getpwuid_request))
        return false;

    auto& req = *(getpwuid_request*)buf.data();

    if (!users.contains(req.uid))
        return send_getpwuid_reply(c, 0, "", "", "");

    const auto& u = users.at(req.uid);

    return send_getpwuid_reply(c, u.gid, u.name, u.dir, u.shell);
}

static bool send_getpwent_reply(client& c, uid_t uid, gid_t gid, string_view name,
                                string_view dir, string_view shell) {
    unique_ptr<uint8_t[]> replybuf;

    auto len = offsetof(getpwent_reply, buf) + name.size() + dir.size() + shell.size();

    replybuf.reset(new uint8_t[len]);
    if (!replybuf)
        return false;

    auto& reply = *(getpwent_reply*)replybuf.get();

    reply.type = secctl_type::getpwent_reply;
    reply.uid = uid;
    reply.gid = gid;
    reply.name_len = name.size();
    reply.dir_len = dir.size();
    reply.shell_len = shell.size();

    memcpy(reply.buf, name.data(), name.size());
    memcpy(reply.buf + name.size(), dir.data(), dir.size());
    memcpy(reply.buf + name.size() + dir.size(), shell.data(), shell.size());

    c.out.emplace_back(make_pair(move(replybuf), len));

    return true;
}

static bool handle_getpwent(client& c, span<const uint8_t> buf) {
    if (buf.size() < sizeof(getpwent_request))
        return false;

    auto& req = *(getpwent_request*)buf.data();

    auto it = users.lower_bound(req.uid);

    if (it == users.end())
        return send_getpwent_reply(c, 0, 0, "", "", "");

    const auto& [uid, u] = *it;

    return send_getpwent_reply(c, uid, u.gid, u.name, u.dir, u.shell);
}

static bool send_getgrnam_reply(client& c, gid_t gid, string_view name,
                                const vector<string>& members) {
    unique_ptr<uint8_t[]> replybuf;

    auto len = offsetof(getgrnam_reply, buf) + name.size();

    for (size_t i = 0; i < members.size(); i++) {
        if (i != 0)
            len++;

        len += members[i].size();
    }

    replybuf.reset(new uint8_t[len]);
    if (!replybuf)
        return false;

    auto& reply = *(getgrnam_reply*)replybuf.get();

    reply.type = secctl_type::getgrnam_reply;
    reply.gid = gid;
    reply.name_len = name.size();
    reply.num_members = members.size();

    memcpy(reply.buf, name.data(), name.size());

    auto ptr = reply.buf + name.size();

    for (size_t i = 0; i < members.size(); i++) {
        if (i != 0) {
            *ptr = 0;
            ptr++;
        }

        memcpy(ptr, members[i].data(), members[i].size());
        ptr += members[i].size();
    }

    c.out.emplace_back(make_pair(move(replybuf), len));

    return true;
}

static bool handle_getgrnam(client& c, span<const uint8_t> buf) {
    if (buf.size() < offsetof(getgrnam_request, name))
        return false;

    auto& req = *(getgrnam_request*)buf.data();

    if (req.name_len > buf.size() - offsetof(getgrnam_request, name))
        return false;

    auto sv = string_view(req.name, req.name_len);

    auto it = group_lookup.find(sv);

    if (it == group_lookup.end())
        return send_getgrnam_reply(c, 0, "", {});

    auto gid = it->second;
    auto& g = groups.at(gid);
    vector<string> members;

    members.reserve(g.members.size());
    for (auto u : g.members) {
        members.push_back(users.at(u).name);
    }

    // FIXME - what if message too large for AF_UNIX?

    return send_getgrnam_reply(c, gid, g.name, members);
}

static bool send_getgrgid_reply(client& c, string_view name,
                                const vector<string>& members) {
    unique_ptr<uint8_t[]> replybuf;

    auto len = offsetof(getgrgid_reply, buf) + name.size();

    for (size_t i = 0; i < members.size(); i++) {
        if (i != 0)
            len++;

        len += members[i].size();
    }

    replybuf.reset(new uint8_t[len]);
    if (!replybuf)
        return false;

    auto& reply = *(getgrgid_reply*)replybuf.get();

    reply.type = secctl_type::getgrgid_reply;
    reply.name_len = name.size();
    reply.num_members = members.size();

    memcpy(reply.buf, name.data(), name.size());

    auto ptr = reply.buf + name.size();

    for (size_t i = 0; i < members.size(); i++) {
        if (i != 0) {
            *ptr = 0;
            ptr++;
        }

        memcpy(ptr, members[i].data(), members[i].size());
        ptr += members[i].size();
    }

    c.out.emplace_back(make_pair(move(replybuf), len));

    return true;
}

static bool handle_getgrgid(client& c, span<const uint8_t> buf) {
    if (buf.size() < sizeof(getgrgid_request))
        return false;

    auto& req = *(getgrgid_request*)buf.data();

    auto it = groups.find(req.gid);

    if (it == groups.end())
        return send_getgrgid_reply(c, "", {});

    auto& g = it->second;
    vector<string> members;

    members.reserve(g.members.size());
    for (auto u : g.members) {
        members.push_back(users.at(u).name);
    }

    // FIXME - what if message too large for AF_UNIX?

    return send_getgrgid_reply(c, g.name, members);
}

static bool send_getgrent_reply(client& c, gid_t gid, string_view name,
                                const vector<string>& members) {
    unique_ptr<uint8_t[]> replybuf;

    auto len = offsetof(getgrent_reply, buf) + name.size();

    for (size_t i = 0; i < members.size(); i++) {
        if (i != 0)
            len++;

        len += members[i].size();
    }

    replybuf.reset(new uint8_t[len]);
    if (!replybuf)
        return false;

    auto& reply = *(getgrent_reply*)replybuf.get();

    reply.type = secctl_type::getgrent_reply;
    reply.gid = gid;
    reply.name_len = name.size();
    reply.num_members = members.size();

    memcpy(reply.buf, name.data(), name.size());

    auto ptr = reply.buf + name.size();

    for (size_t i = 0; i < members.size(); i++) {
        if (i != 0) {
            *ptr = 0;
            ptr++;
        }

        memcpy(ptr, members[i].data(), members[i].size());
        ptr += members[i].size();
    }

    c.out.emplace_back(make_pair(move(replybuf), len));

    return true;
}

static bool handle_getgrent(client& c, span<const uint8_t> buf) {
    if (buf.size() < sizeof(getgrent_request))
        return false;

    auto& req = *(getgrent_request*)buf.data();

    auto it = groups.lower_bound(req.gid);

    if (it == groups.end())
        return send_getgrent_reply(c, 0, "", {});

    const auto& [gid, g] = *it;

    vector<string> members;

    members.reserve(g.members.size());
    for (auto u : g.members) {
        members.push_back(users.at(u).name);
    }

    return send_getgrent_reply(c, gid, g.name, members);
}

static void send_error(client& c) {
    unique_ptr<uint8_t[]> replybuf;

    replybuf.reset(new uint8_t[sizeof(secctl_msg)]);
    if (!replybuf) {
        print_stderr("new failed\n");
        return;
    }

    auto& msg = *(secctl_msg*)replybuf.get();

    msg.type = secctl_type::error;

    c.out.emplace_back(make_pair(move(replybuf), sizeof(secctl_msg)));
}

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

    unlink(SECCTL_SOCKET_PATH);

    name.sun_family = AF_UNIX;
    strcpy(name.sun_path, SECCTL_SOCKET_PATH);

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

    vector<client> clients;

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

            clients.emplace_back(fd);

            pfds.emplace_back();
            pfds.back().fd = fd;
            pfds.back().events = POLLIN;
        }

        for (size_t i = 1; i < pfds.size(); i++) {
            auto& c = clients[i - 1];

            if (pfds[i].revents & POLLIN) {
                while (true) {
                    uint8_t buf[PAGE_SIZE];

                    auto ret = recv(c.fd.get(), (char*)buf, sizeof(buf), 0);
                    if (ret < 0) {
                        if (*_errno() == EAGAIN)
                            break;

                        print_stderr("recv failed (errno {})\n",
                                     errno_to_string_view(*_errno()));

                        pfds[i].revents |= POLLHUP; // so we drop the FD
                        break;
                    } else if (ret == 0)
                        break;

                    bool okay = false;

                    if ((size_t)ret >= sizeof(secctl_msg)) {
                        auto& msg = *(secctl_msg*)buf;

                        switch (msg.type) {
                            using enum secctl_type;

                            case getpwnam_request:
                                okay = handle_getpwnam(c, span(buf, (size_t)ret));
                                break;

                            case getpwuid_request:
                                okay = handle_getpwuid(c, span(buf, (size_t)ret));
                                break;

                            case getpwent_request:
                                okay = handle_getpwent(c, span(buf, (size_t)ret));
                                break;

                            case getgrnam_request:
                                okay = handle_getgrnam(c, span(buf, (size_t)ret));
                                break;

                            case getgrgid_request:
                                okay = handle_getgrgid(c, span(buf, (size_t)ret));
                                break;

                            case getgrent_request:
                                okay = handle_getgrent(c, span(buf, (size_t)ret));
                                break;

                            default:
                                break;
                        }
                    }

                    if (!okay)
                        send_error(c);
                }

                if (!c.out.empty()) {
                    pfds[i].revents |= POLLOUT; // try to send new messages straightaway
                    pfds[i].events |= POLLOUT;
                }
            }

            if (pfds[i].revents & POLLOUT) {
                while (!c.out.empty()) {
                    const auto& [msg, len] = c.out.front();

                    auto ret = send(c.fd.get(), (char*)msg.get(), (int)len, 0);
                    if (ret < 0) {
                        if (*_errno() == EAGAIN)
                            break;

                        print_stderr("send failed (errno {})\n",
                                     errno_to_string_view(*_errno()));

                        pfds[i].revents |= POLLHUP; // so we drop the FD
                        break;
                    }

                    c.out.pop_front();
                }

                if (c.out.empty())
                    pfds[i].events &= ~POLLOUT;
            }

            if (pfds[i].revents & POLLHUP) {
                pfds.erase(pfds.begin() + i);
                clients.erase(clients.begin() + i - 1);
                break;
            }
        }
    }

    return 0;
}
