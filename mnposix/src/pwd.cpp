// SPDX-License-Identifier: LGPL-2.1-or-later
#include <pwd.h>
#include <grp.h>
#include <string.h>
#include <unistd.h>
#include <errno.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <memory>
#include <string_view>

import unique_fd;
import secctl;
import pagesize;

#undef errno
import errno;

using namespace std;

static char static_buf[1024];
static char static_buf2[1024];

static uid_t next_uid = 0;
static struct passwd pwent;
static char pwent_buf[1024];

static int getpwent_socket = -1;

extern "C"
int getpwuid_r(uid_t uid, struct passwd* pwd, char* buf, size_t size,
               struct passwd** result) {
    unique_fd sock;
    sockaddr_un un;
    getpwuid_request req;
    uint8_t reply[PAGE_SIZE];

    un.sun_family = AF_UNIX;
    strcpy(un.sun_path, SECCTL_SOCKET_PATH);

    if (auto fd = socket(AF_UNIX, SOCK_SEQPACKET, 0); fd < 0)
        return *_errno();
    else
        sock.reset(fd);

    if (connect(sock.get(), (sockaddr*)&un, sizeof(un)))
        return *_errno();

    req.type = secctl_type::getpwuid_request;
    req.uid = uid;

    if (auto ret = send(sock.get(), (char*)&req, (int)sizeof(req), 0); ret < 0)
        return *_errno();

    auto bytes = recv(sock.get(), (char*)reply, sizeof(reply), 0);
    if (bytes < 0)
        return *_errno();

    if ((size_t)bytes < sizeof(secctl_msg))
        return EIO;

    auto& msg = *(secctl_msg*)reply;

    if (msg.type != secctl_type::getpwuid_reply)
        return EIO;

    auto& msg2 = *(getpwuid_reply*)reply;

    if ((size_t)bytes < offsetof(getpwuid_reply, buf))
        return EIO;

    if ((size_t)bytes < offsetof(getpwuid_reply, buf) + msg2.name_len + msg2.dir_len + msg2.shell_len)
        return EIO;

    auto reply_name = string_view(msg2.buf, msg2.name_len);
    auto reply_dir = string_view(msg2.buf + msg2.name_len, msg2.dir_len);
    auto reply_shell = string_view(msg2.buf + msg2.name_len + msg2.dir_len,
                                   msg2.shell_len);

    if (reply_name.empty()) { // no such user
        *result = nullptr;
        return 0;
    }

    if (size < reply_name.size() + 1 + reply_dir.size() + 1 + reply_shell.size() + 1)
        return ERANGE;

    memcpy(buf, reply_name.data(), reply_name.size());
    buf[reply_name.size()] = 0;

    memcpy(buf + reply_name.size() + 1, reply_dir.data(), reply_dir.size());
    buf[reply_name.size() + 1 + reply_dir.size()] = 0;

    memcpy(buf + reply_name.size() + 1 + reply_dir.size() + 1, reply_shell.data(),
           reply_shell.size());
    buf[reply_name.size() + 1 + reply_dir.size() + 1 + reply_shell.size()] = 0;

    pwd->pw_name = buf;
    pwd->pw_uid = uid;
    pwd->pw_gid = msg2.gid;
    pwd->pw_dir = buf + reply_name.size() + 1;
    pwd->pw_shell = buf + reply_name.size() + 1 + reply_dir.size() + 1;

    *result = pwd;

    return 0;
}

extern "C"
struct passwd* getpwuid(uid_t uid) {
    static struct passwd pwd;
    struct passwd* result;

    if (getpwuid_r(uid, &pwd, static_buf, sizeof(static_buf), &result) != 0)
        return nullptr;

    return result;
}

extern "C"
int getpwnam_r(const char* name, struct passwd* pwd, char* buf, size_t size,
               struct passwd** result) {
    unique_fd sock;
    sockaddr_un un;
    unique_ptr<uint8_t[]> reqbuf;
    uint8_t reply[PAGE_SIZE];

    un.sun_family = AF_UNIX;
    strcpy(un.sun_path, SECCTL_SOCKET_PATH);

    if (auto fd = socket(AF_UNIX, SOCK_SEQPACKET, 0); fd < 0)
        return *_errno();
    else
        sock.reset(fd);

    if (connect(sock.get(), (sockaddr*)&un, sizeof(un)))
        return *_errno();

    auto name_len = strlen(name);

    reqbuf.reset(new uint8_t[offsetof(getpwnam_request, name) + name_len]);
    if (!reqbuf)
        return ENOMEM;

    auto& req = *(getpwnam_request*)reqbuf.get();

    req.type = secctl_type::getpwnam_request;
    req.name_len = name_len;
    memcpy(req.name, name, name_len);

    if (auto ret = send(sock.get(), (char*)&req, (int)(offsetof(getpwnam_request, name) + name_len), 0); ret < 0)
        return *_errno();

    auto bytes = recv(sock.get(), (char*)reply, sizeof(reply), 0);
    if (bytes < 0)
        return *_errno();

    if ((size_t)bytes < sizeof(secctl_msg))
        return EIO;

    auto& msg = *(secctl_msg*)reply;

    if (msg.type != secctl_type::getpwnam_reply)
        return EIO;

    auto& msg2 = *(getpwnam_reply*)reply;

    if ((size_t)bytes < offsetof(getpwnam_reply, buf))
        return EIO;

    if ((size_t)bytes < offsetof(getpwnam_reply, buf) + msg2.name_len + msg2.dir_len + msg2.shell_len)
        return EIO;

    auto reply_name = string_view(msg2.buf, msg2.name_len);
    auto reply_dir = string_view(msg2.buf + msg2.name_len, msg2.dir_len);
    auto reply_shell = string_view(msg2.buf + msg2.name_len + msg2.dir_len,
                                   msg2.shell_len);

    if (reply_name.empty()) { // no such user
        *result = nullptr;
        return 0;
    }

    if (size < reply_name.size() + 1 + reply_dir.size() + 1 + reply_shell.size() + 1)
        return ERANGE;

    memcpy(buf, reply_name.data(), reply_name.size());
    buf[reply_name.size()] = 0;

    memcpy(buf + reply_name.size() + 1, reply_dir.data(), reply_dir.size());
    buf[reply_name.size() + 1 + reply_dir.size()] = 0;

    memcpy(buf + reply_name.size() + 1 + reply_dir.size() + 1, reply_shell.data(),
           reply_shell.size());
    buf[reply_name.size() + 1 + reply_dir.size() + 1 + reply_shell.size()] = 0;

    pwd->pw_name = buf;
    pwd->pw_uid = msg2.uid;
    pwd->pw_gid = msg2.gid;
    pwd->pw_dir = buf + reply_name.size() + 1;
    pwd->pw_shell = buf + reply_name.size() + 1 + reply_dir.size() + 1;

    *result = pwd;

    return 0;
}

extern "C"
struct passwd* getpwnam(const char* name) {
    static struct passwd pwd;
    struct passwd* result;

    if (getpwnam_r(name, &pwd, static_buf2, sizeof(static_buf2), &result) != 0)
        return nullptr;

    return result;
}

extern "C"
int getgrgid_r(gid_t gid, struct group* grp, char* buf, size_t size,
               struct group** result) {
    unique_fd sock;
    sockaddr_un un;
    uint8_t reply[PAGE_SIZE];
    size_t needed_size;
    getgrgid_request req;

    un.sun_family = AF_UNIX;
    strcpy(un.sun_path, SECCTL_SOCKET_PATH);

    if (auto fd = socket(AF_UNIX, SOCK_SEQPACKET, 0); fd < 0)
        return *_errno();
    else
        sock.reset(fd);

    if (connect(sock.get(), (sockaddr*)&un, sizeof(un)))
        return *_errno();

    req.type = secctl_type::getgrgid_request;
    req.gid = gid;

    if (auto ret = send(sock.get(), (char*)&req, (int)sizeof(req), 0); ret < 0)
        return *_errno();

    auto bytes = recv(sock.get(), (char*)reply, sizeof(reply), 0);
    if (bytes < 0)
        return *_errno();

    if ((size_t)bytes < sizeof(secctl_msg))
        return EIO;

    auto& msg = *(secctl_msg*)reply;

    if (msg.type != secctl_type::getgrgid_reply)
        return EIO;

    auto& msg2 = *(getgrgid_reply*)reply;

    if ((size_t)bytes < offsetof(getgrgid_reply, buf))
        return EIO;

    if ((size_t)bytes < offsetof(getgrgid_reply, buf) + msg2.name_len)
        return EIO;

    auto reply_name = string_view(msg2.buf, msg2.name_len);
    auto reply_members = string_view(msg2.buf + msg2.name_len, bytes - offsetof(getgrgid_reply, buf) - msg2.name_len);

    if (reply_name.empty()) { // no such group
        *result = nullptr;
        return 0;
    }

    needed_size = reply_name.size() + 1;
    needed_size += (msg2.num_members + 1) * sizeof(char*);

    if (msg2.num_members > 0)
        needed_size += reply_members.size() + 1;

    if (size < needed_size)
        return ERANGE;

    auto members = (char**)buf;

    auto ptr = buf + (sizeof(char*) * (msg2.num_members + 1));
    auto m = reply_members;

    for (size_t i = 0; i < msg2.num_members; i++) {
        members[i] = ptr;

        auto zero = m.find('\0');

        if (zero == string_view::npos) {
            memcpy(ptr, m.data(), m.size());
            ptr[m.size()] = 0;
            ptr += m.size() + 1;
        } else {
            memcpy(ptr, m.data(), zero + 1);
            ptr += zero + 1;

            m = string_view(m.data() + zero + 1, m.size() - zero - 1);
        }
    }

    members[msg2.num_members] = nullptr;

    grp->gr_name = ptr;
    grp->gr_gid = gid;
    grp->gr_mem = members;

    memcpy(grp->gr_name, reply_name.data(), reply_name.size());
    grp->gr_name[reply_name.size()] = 0;

    *result = grp;

    return 0;
}

extern "C"
int getgrnam_r(const char* name, struct group* grp, char* buf, size_t size,
               struct group** result) {
    unique_fd sock;
    sockaddr_un un;
    unique_ptr<uint8_t[]> reqbuf;
    uint8_t reply[PAGE_SIZE];
    size_t needed_size;

    un.sun_family = AF_UNIX;
    strcpy(un.sun_path, SECCTL_SOCKET_PATH);

    if (auto fd = socket(AF_UNIX, SOCK_SEQPACKET, 0); fd < 0)
        return *_errno();
    else
        sock.reset(fd);

    if (connect(sock.get(), (sockaddr*)&un, sizeof(un)))
        return *_errno();

    auto name_len = strlen(name);

    reqbuf.reset(new uint8_t[offsetof(getgrnam_request, name) + name_len]);
    if (!reqbuf)
        return ENOMEM;

    auto& req = *(getgrnam_request*)reqbuf.get();

    req.type = secctl_type::getgrnam_request;
    req.name_len = name_len;
    memcpy(req.name, name, name_len);

    if (auto ret = send(sock.get(), (char*)&req, (int)(offsetof(getgrnam_request, name) + name_len), 0); ret < 0)
        return *_errno();

    auto bytes = recv(sock.get(), (char*)reply, sizeof(reply), 0);
    if (bytes < 0)
        return *_errno();

    if ((size_t)bytes < sizeof(secctl_msg))
        return EIO;

    auto& msg = *(secctl_msg*)reply;

    if (msg.type != secctl_type::getgrnam_reply)
        return EIO;

    auto& msg2 = *(getgrnam_reply*)reply;

    if ((size_t)bytes < offsetof(getgrnam_reply, buf))
        return EIO;

    if ((size_t)bytes < offsetof(getgrnam_reply, buf) + msg2.name_len)
        return EIO;

    auto reply_name = string_view(msg2.buf, msg2.name_len);
    auto reply_members = string_view(msg2.buf + msg2.name_len, bytes - offsetof(getgrnam_reply, buf) - msg2.name_len);

    if (reply_name.empty()) { // no such group
        *result = nullptr;
        return 0;
    }

    needed_size = reply_name.size() + 1;
    needed_size += (msg2.num_members + 1) * sizeof(char*);

    if (msg2.num_members > 0)
        needed_size += reply_members.size() + 1;

    if (size < needed_size)
        return ERANGE;

    auto members = (char**)buf;

    auto ptr = buf + (sizeof(char*) * (msg2.num_members + 1));
    auto m = reply_members;

    for (size_t i = 0; i < msg2.num_members; i++) {
        members[i] = ptr;

        auto zero = m.find('\0');

        if (zero == string_view::npos) {
            memcpy(ptr, m.data(), m.size());
            ptr[m.size()] = 0;
            ptr += m.size() + 1;
        } else {
            memcpy(ptr, m.data(), zero + 1);
            ptr += zero + 1;

            m = string_view(m.data() + zero + 1, m.size() - zero - 1);
        }
    }

    members[msg2.num_members] = nullptr;

    grp->gr_name = ptr;
    grp->gr_gid = msg2.gid;
    grp->gr_mem = members;

    memcpy(grp->gr_name, reply_name.data(), reply_name.size());
    grp->gr_name[reply_name.size()] = 0;

    *result = grp;

    return 0;
}

extern "C"
struct group* getgrgid(gid_t gid) {
    static struct group grp;
    alignas(8) static char buf[1024];
    struct group* result;

    if (getgrgid_r(gid, &grp, buf, sizeof(buf), &result) != 0)
        return nullptr;

    return result;
}

extern "C"
struct group* getgrnam(const char* name) {
    static struct group grp;
    alignas(8) static char buf[1024];
    struct group* result;

    if (getgrnam_r(name, &grp, buf, sizeof(buf), &result) != 0)
        return nullptr;

    return result;
}

extern "C"
int getlogin_r(char* name, size_t namesize) {
    char buf[256];
    passwd pwd;
    passwd* res;

    auto ret = getpwuid_r(getuid(), &pwd, buf, sizeof(buf), &res);
    if (ret != 0)
        return ret;

    if (!res)
        return ENXIO;

    if (strlen(res->pw_name) >= namesize)
        return ERANGE;

    strcpy(name, res->pw_name);

    return 0;
}

extern "C"
char* getlogin(void) {
    static char buf[256];

    if (getlogin_r(buf, sizeof(buf)) != 0)
        return nullptr;

    return buf;
}

extern "C"
void endpwent() {
    if (getpwent_socket != -1) {
        close(getpwent_socket);
        getpwent_socket = -1;
    }

    next_uid = 0;
}

extern "C"
struct passwd* getpwent(void) {
    getpwent_request req;
    uint8_t reply[PAGE_SIZE];

    if (getpwent_socket == -1) {
        sockaddr_un un;

        un.sun_family = AF_UNIX;
        strcpy(un.sun_path, SECCTL_SOCKET_PATH);

        auto fd = socket(AF_UNIX, SOCK_SEQPACKET, 0);
        if (fd < 0)
            return nullptr;

        if (connect(fd, (sockaddr*)&un, sizeof(un))) {
            close(fd);
            return nullptr;
        }

        getpwent_socket = fd;
    }

    req.type = secctl_type::getpwent_request;
    req.uid = next_uid;

    if (auto ret = send(getpwent_socket, (char*)&req, (int)sizeof(req), 0); ret < 0) {
        close(getpwent_socket);
        getpwent_socket = -1;
        return nullptr;
    }

    auto bytes = recv(getpwent_socket, (char*)reply, sizeof(reply), 0);
    if (bytes < 0) {
        close(getpwent_socket);
        getpwent_socket = -1;
        return nullptr;
    }

    if ((size_t)bytes < sizeof(secctl_msg)) {
        close(getpwent_socket);
        getpwent_socket = -1;
        *_errno() = EIO;
        return nullptr;
    }

    auto& msg = *(secctl_msg*)reply;

    if (msg.type != secctl_type::getpwent_reply) {
        *_errno() = EIO;
        return nullptr;
    }

    auto& msg2 = *(getpwent_reply*)reply;

    if ((size_t)bytes < offsetof(getpwent_reply, buf)) {
        *_errno() = EIO;
        return nullptr;
    }

    if ((size_t)bytes < offsetof(getpwent_reply, buf) + msg2.name_len + msg2.dir_len + msg2.shell_len) {
        *_errno() = EIO;
        return nullptr;
    }

    auto reply_name = string_view(msg2.buf, msg2.name_len);
    auto reply_dir = string_view(msg2.buf + msg2.name_len, msg2.dir_len);
    auto reply_shell = string_view(msg2.buf + msg2.name_len + msg2.dir_len,
                                   msg2.shell_len);

    if (reply_name.empty()) // no such user
        return nullptr;

    if (sizeof(pwent_buf) < reply_name.size() + 1 + reply_dir.size() + 1 + reply_shell.size() + 1) {
        *_errno() = ERANGE;
        return nullptr;
    }

    memcpy(pwent_buf, reply_name.data(), reply_name.size());
    pwent_buf[reply_name.size()] = 0;

    memcpy(pwent_buf + reply_name.size() + 1, reply_dir.data(), reply_dir.size());
    pwent_buf[reply_name.size() + 1 + reply_dir.size()] = 0;

    memcpy(pwent_buf + reply_name.size() + 1 + reply_dir.size() + 1, reply_shell.data(),
           reply_shell.size());
    pwent_buf[reply_name.size() + 1 + reply_dir.size() + 1 + reply_shell.size()] = 0;

    pwent.pw_name = pwent_buf;
    pwent.pw_uid = msg2.uid;
    pwent.pw_gid = msg2.gid;
    pwent.pw_dir = pwent_buf + reply_name.size() + 1;
    pwent.pw_shell = pwent_buf + reply_name.size() + 1 + reply_dir.size() + 1;

    next_uid = msg2.uid + 1;

    return &pwent;
}

extern "C"
void setpwent() {
    next_uid = 0;
}
