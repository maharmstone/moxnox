// SPDX-License-Identifier: LGPL-2.1-or-later
#include <unistd.h>
#include <string.h>
#include <grp.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <memory>
#include <string_view>

import nt;
import ucrtbase;
import secctl;
import pagesize;

#undef errno
import errno;

using namespace std;

static gid_t next_gid = 0;
static struct group grent;
alignas(8) static char grent_buf[1024];

static int getgrent_socket = -1;

extern "C"
uid_t getuid() {
    nt_status status;

    struct {
        TOKEN_USER user;
        char sid[68];
    } buf;

    status = NtQueryInformationToken(NtCurrentProcessToken(),
                                     TOKEN_INFORMATION_CLASS::User,
                                     &buf, sizeof(buf), nullptr);
    if (!success(status)) {
        // can't return error
        return UID_NOBODY;
    }

    return sid_to_uid(*buf.user.User.Sid);
}

extern "C"
gid_t getgid() {
    nt_status status;

    struct {
        TOKEN_PRIMARY_GROUP group;
        char sid[68];
    } buf;

    status = NtQueryInformationToken(NtCurrentProcessToken(),
                                     TOKEN_INFORMATION_CLASS::PrimaryGroup,
                                     &buf, sizeof(buf), nullptr);
    if (!success(status)) {
        // can't return error
        return GID_NOBODY;
    }

    return sid_to_gid(*buf.group.PrimaryGroup);
}

extern "C"
uid_t geteuid() {
    nt_status status;

    struct {
        TOKEN_USER user;
        char sid[68];
    } buf;

    status = NtQueryInformationToken(NtCurrentThreadEffectiveToken(),
                                     TOKEN_INFORMATION_CLASS::User,
                                     &buf, sizeof(buf), nullptr);
    if (!success(status)) {
        // can't return error
        return UID_NOBODY;
    }

    return sid_to_uid(*buf.user.User.Sid);
}

extern "C"
gid_t getegid() {
    nt_status status;

    struct {
        TOKEN_PRIMARY_GROUP group;
        char sid[68];
    } buf;

    status = NtQueryInformationToken(NtCurrentThreadEffectiveToken(),
                                     TOKEN_INFORMATION_CLASS::PrimaryGroup,
                                     &buf, sizeof(buf), nullptr);
    if (!success(status)) {
        // can't return error
        return GID_NOBODY;
    }

    return sid_to_gid(*buf.group.PrimaryGroup);
}

extern "C"
int getresuid(uid_t* ruid, uid_t* euid, uid_t* suid) {
    *ruid = getuid();
    *euid = geteuid();
    *suid = *ruid;

    return 0;
}

extern "C"
int getresgid(gid_t* rgid, gid_t* egid, gid_t* sgid) {
    *rgid = getgid();
    *egid = getegid();
    *sgid = *rgid;

    return 0;
}

extern "C"
void endgrent() {
    if (getgrent_socket != -1) {
        close(getgrent_socket);
        getgrent_socket = -1;
    }

    next_gid = 0;
}

extern "C"
struct group* getgrent() {
    getgrent_request req;
    uint8_t reply[PAGE_SIZE];
    size_t needed_size;

    if (getgrent_socket == -1) {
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

        getgrent_socket = fd;
    }

    req.type = secctl_type::getgrent_request;
    req.gid = next_gid;

    if (auto ret = send(getgrent_socket, (char*)&req, (int)sizeof(req), 0); ret < 0) {
        close(getgrent_socket);
        getgrent_socket = -1;
        return nullptr;
    }

    auto bytes = recv(getgrent_socket, (char*)reply, sizeof(reply), 0);
    if (bytes < 0) {
        close(getgrent_socket);
        getgrent_socket = -1;
        return nullptr;
    }

    if ((size_t)bytes < sizeof(secctl_msg)) {
        close(getgrent_socket);
        getgrent_socket = -1;
        *_errno() = EIO;
        return nullptr;
    }

    auto& msg = *(secctl_msg*)reply;

    if (msg.type != secctl_type::getgrent_reply) {
        *_errno() = EIO;
        return nullptr;
    }

    auto& msg2 = *(getgrent_reply*)reply;

    if ((size_t)bytes < offsetof(getgrent_reply, buf)) {
        *_errno() = EIO;
        return nullptr;
    }

    if ((size_t)bytes < offsetof(getgrent_reply, buf) + msg2.name_len) {
        *_errno() = EIO;
        return nullptr;
    }

    auto reply_name = string_view(msg2.buf, msg2.name_len);
    auto reply_members = string_view(msg2.buf + msg2.name_len, bytes - offsetof(getgrent_reply, buf) - msg2.name_len);

    if (reply_name.empty()) // no such group
        return nullptr;

    needed_size = reply_name.size() + 1;
    needed_size += (msg2.num_members + 1) * sizeof(char*);

    if (msg2.num_members > 0)
        needed_size += reply_members.size() + 1;

    if (sizeof(grent_buf) < needed_size) {
        *_errno() = ERANGE;
        return nullptr;
    }

    auto members = (char**)grent_buf;

    auto ptr = grent_buf + (sizeof(char*) * (msg2.num_members + 1));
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

    grent.gr_name = ptr;
    grent.gr_gid = msg2.gid;
    grent.gr_mem = members;

    memcpy(grent.gr_name, reply_name.data(), reply_name.size());
    grent.gr_name[reply_name.size()] = 0;

    next_gid = msg2.gid + 1;

    return &grent;
}

extern "C"
void setgrent() {
    next_gid = 0;
}

extern "C"
int setuid(uid_t uid) {
    // FIXME

    if (uid != 0) {
        *_errno() = EINVAL;
        return -1;
    }

    return 0;
}

extern "C"
int setgid(gid_t gid) {
    // FIXME

    if (gid != 0) {
        *_errno() = EINVAL;
        return -1;
    }

    return 0;
}

extern "C"
int seteuid(uid_t uid) {
    // FIXME

    if (uid != 0) {
        *_errno() = EINVAL;
        return -1;
    }

    return 0;
}

extern "C"
int setegid(gid_t gid) {
    // FIXME

    if (gid != 0) {
        *_errno() = EINVAL;
        return -1;
    }

    return 0;
}

extern "C"
int setresuid(uid_t ruid, uid_t euid, uid_t suid) {
    // FIXME

    if (ruid != 0 && ruid != (uid_t)-1) {
        *_errno() = EINVAL;
        return -1;
    }

    if (euid != 0 && euid != (uid_t)-1) {
        *_errno() = EINVAL;
        return -1;
    }

    if (suid != 0 && suid != (uid_t)-1) {
        *_errno() = EINVAL;
        return -1;
    }

    return 0;
}

extern "C"
int setresgid(gid_t rgid, gid_t egid, gid_t sgid) {
    // FIXME

    if (rgid != 0 && rgid != (gid_t)-1) {
        *_errno() = EINVAL;
        return -1;
    }

    if (egid != 0 && egid != (gid_t)-1) {
        *_errno() = EINVAL;
        return -1;
    }

    if (sgid != 0 && sgid != (gid_t)-1) {
        *_errno() = EINVAL;
        return -1;
    }

    return 0;
}

extern "C"
int getgroups(int gidsetsize, gid_t* grouplist) {
    nt_status status;
    uint32_t retlen;
    gid_t primary_group = getgid();
    unique_ptr<uint8_t[]> buf;

    if (gidsetsize < 0) {
        *_errno() = EINVAL;
        return -1;
    }

    status = NtQueryInformationToken(NtCurrentProcessToken(),
                                     TOKEN_INFORMATION_CLASS::Groups,
                                     nullptr, 0, &retlen);
    if (status != nt_status::BUFFER_TOO_SMALL) {
        *_errno() = nt_status_to_errno(status);
        return -1;
    }

    buf.reset(new uint8_t[retlen]);
    if (!buf) {
        *_errno() = ENOMEM;
        return -1;
    }

    status = NtQueryInformationToken(NtCurrentProcessToken(),
                                     TOKEN_INFORMATION_CLASS::Groups,
                                     buf.get(), retlen, nullptr);
    if (!success(status)) {
        *_errno() = nt_status_to_errno(status);
        return -1;
    }

    auto& g = *(TOKEN_GROUPS*)buf.get();
    size_t count = 0;

    for (uint32_t i = 0; i < g.GroupCount; i++) {
        auto gid = sid_to_gid(*g.Groups[i].Sid);

        if (gid == GID_NOBODY || gid == primary_group)
            continue;

        count++;
    }

    if (count == 0)
        return 0;

    if (gidsetsize == 0)
        return (int)count;

    if ((size_t)gidsetsize < count) {
        *_errno() = EINVAL;
        return -1;
    }

    for (uint32_t i = 0; i < g.GroupCount; i++) {
        auto gid = sid_to_gid(*g.Groups[i].Sid);

        if (gid == GID_NOBODY || gid == primary_group)
            continue;

        *grouplist = gid;
        grouplist++;
    }

    return (int)count;
}
