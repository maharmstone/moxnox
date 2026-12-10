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
import unique_fd;
import unique_handle;
import moxnox_ioctls;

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

static bool check_privilege(const LUID& priv) {
    nt_status status;
    uint32_t retlen;
    unique_ptr<uint8_t[]> privsbuf;

    status = NtQueryInformationToken(NtCurrentThreadEffectiveToken(),
                                     TOKEN_INFORMATION_CLASS::Privileges,
                                     nullptr, 0, &retlen);
    if (status != nt_status::BUFFER_TOO_SMALL)
        return false;

    privsbuf.reset(new uint8_t[retlen]);
    if (!privsbuf)
        return false;

    auto& privs = *(TOKEN_PRIVILEGES*)privsbuf.get();

    status = NtQueryInformationToken(NtCurrentThreadEffectiveToken(),
                                     TOKEN_INFORMATION_CLASS::Privileges,
                                     &privs, retlen, &retlen);
    if (!success(status))
        return false;

    for (size_t i = 0; i < privs.PrivilegeCount; i++) {
        if (privs.Privileges[i].Luid.LowPart == priv.LowPart &&
            privs.Privileges[i].Luid.HighPart == priv.HighPart) {
            return true;
        }
    }

    return false;
}

static unique_handle get_setuid_token(uid_t uid) {
    nt_status status;
    sockaddr_un un;
    unique_fd sock;
    setuid_request req;
    uint8_t reply[PAGE_SIZE];
    MOXNOX_SOCKET_RECVMSG p;
    iovec vec;
    size_t bytes, num_handles;
    HANDLE h;
    IO_STATUS_BLOCK iosb;
    unique_handle token;

    if (!check_privilege(tcb_privilege)) {
        *_errno() = EPERM;
        return {};
    }

    un.sun_family = AF_UNIX;
    strcpy(un.sun_path, SECCTL_SOCKET_PATH);

    if (auto fd = socket(AF_UNIX, SOCK_SEQPACKET, 0); fd < 0) {
        return {};
    } else
        sock.reset(fd);

    if (connect(sock.get(), (sockaddr*)&un, sizeof(un)))
        return {};

    req.type = secctl_type::setuid_request;
    req.uid = uid;

    if (auto ret = send(sock.get(), (char*)&req, (int)sizeof(setuid_request), 0); ret < 0)
        return {};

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
    p.handles = &h;

    auto sockh = _get_osfhandle(sock.get());
    if (sockh == -1)
        return {};

    while (true) {
        status = NtDeviceIoControlFile((HANDLE)sockh, 0, nullptr, nullptr, &iosb,
                                       IOCTL_MOXNOX_SOCKET_RECVMSG, &p,
                                       sizeof(MOXNOX_SOCKET_RECVMSG), nullptr, 0);
        if ((status == nt_status::USER_APC && bytes == 0) || status == nt_status::ALERTED)
            continue;
        else if (!success(status)) {
            *_errno() = nt_status_to_errno(status);
            return {};
        }

        break;
    }

    if (bytes < sizeof(secctl_msg)) {
        *_errno() = EINVAL;
        return {};
    }

    auto& msg = *(secctl_msg*)reply;

    if (num_handles > 0)
        token = unique_handle{h};

    if (msg.type != secctl_type::login_reply_success) {
        *_errno() = EINVAL;
        return {};
    }

    return token;
}

extern "C"
int setuid(uid_t uid) {
    nt_status status;
    PROCESS_ACCESS_TOKEN pat;

    // revert impersonation if process uid

    // FIXME - this also undoes a setegid call
    if (uid == getuid()) {
        HANDLE h = 0;

        status = NtSetInformationThread(NtCurrentThread(), THREAD_INFORMATION_CLASS::ImpersonationToken,
                                        &h, sizeof(h));
        if (!success(status)) {
            *_errno() = nt_status_to_errno(status);
            return -1;
        }

        return 0;
    }

    // get setuid token from init
    auto token = get_setuid_token(uid);
    if (!token)
        return -1;

    // set on process

    pat.Token = token.get();
    pat.Thread = 0;

    status = NtSetInformationProcess(NtCurrentProcess(),
                                     PROCESS_INFORMATION_CLASS::AccessToken,
                                     &pat, sizeof(pat));
    if (!success(status)) {
        *_errno() = nt_status_to_errno(status);
        return -1;
    }

    return 0;
}

static unique_handle get_setgid_token(gid_t gid) {
    nt_status status;
    sockaddr_un un;
    unique_fd sock;
    setgid_request req;
    uint8_t reply[PAGE_SIZE];
    MOXNOX_SOCKET_RECVMSG p;
    iovec vec;
    size_t bytes, num_handles;
    HANDLE h;
    IO_STATUS_BLOCK iosb;
    unique_handle token;

    if (!check_privilege(tcb_privilege)) {
        *_errno() = EPERM;
        return {};
    }

    un.sun_family = AF_UNIX;
    strcpy(un.sun_path, SECCTL_SOCKET_PATH);

    if (auto fd = socket(AF_UNIX, SOCK_SEQPACKET, 0); fd < 0) {
        return {};
    } else
        sock.reset(fd);

    if (connect(sock.get(), (sockaddr*)&un, sizeof(un)))
        return {};

    req.type = secctl_type::setgid_request;
    req.gid = gid;

    if (auto ret = send(sock.get(), (char*)&req, (int)sizeof(setgid_request), 0); ret < 0)
        return {};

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
    p.handles = &h;

    auto sockh = _get_osfhandle(sock.get());
    if (sockh == -1)
        return {};

    while (true) {
        status = NtDeviceIoControlFile((HANDLE)sockh, 0, nullptr, nullptr, &iosb,
                                       IOCTL_MOXNOX_SOCKET_RECVMSG, &p,
                                       sizeof(MOXNOX_SOCKET_RECVMSG), nullptr, 0);
        if ((status == nt_status::USER_APC && bytes == 0) || status == nt_status::ALERTED)
            continue;
        else if (!success(status)) {
            *_errno() = nt_status_to_errno(status);
            return {};
        }

        break;
    }

    if (bytes < sizeof(secctl_msg)) {
        *_errno() = EINVAL;
        return {};
    }

    auto& msg = *(secctl_msg*)reply;

    if (num_handles > 0)
        token = unique_handle{h};

    if (msg.type != secctl_type::login_reply_success) {
        *_errno() = EINVAL;
        return {};
    }

    return token;
}

extern "C"
int setgid(gid_t gid) {
    nt_status status;
    PROCESS_ACCESS_TOKEN pat;

    // revert impersonation if process gid

    // FIXME - this also undoes a seteuid call
    if (gid == getgid()) {
        HANDLE h = 0;

        status = NtSetInformationThread(NtCurrentThread(), THREAD_INFORMATION_CLASS::ImpersonationToken,
                                        &h, sizeof(h));
        if (!success(status)) {
            *_errno() = nt_status_to_errno(status);
            return -1;
        }

        return 0;
    }

    // get setgid token from init
    auto token = get_setgid_token(gid);
    if (!token)
        return -1;

    // set on process

    pat.Token = token.get();
    pat.Thread = 0;

    status = NtSetInformationProcess(NtCurrentProcess(),
                                     PROCESS_INFORMATION_CLASS::AccessToken,
                                     &pat, sizeof(pat));
    if (!success(status)) {
        *_errno() = nt_status_to_errno(status);
        return -1;
    }

    return 0;
}

extern "C"
int seteuid(uid_t uid) {
    nt_status status;
    HANDLE h;

    // FIXME - should be process-wide rather than per thread

    if (uid == geteuid())
        return 0;

    // handle reverting to process token

    // FIXME - this also undoes a setegid call
    if (uid == getuid()) {
        HANDLE h = 0;

        status = NtSetInformationThread(NtCurrentThread(), THREAD_INFORMATION_CLASS::ImpersonationToken,
                                        &h, sizeof(h));
        if (!success(status)) {
            *_errno() = nt_status_to_errno(status);
            return -1;
        }

        return 0;
    }

    // get setuid token from init
    auto token = get_setuid_token(uid);
    if (!token)
        return -1;

    // transform into impersonation token

    status = NtDuplicateToken(token.get(), TOKEN_IMPERSONATE, nullptr, true,
                              TOKEN_TYPE::Impersonation, &h);
    if (!success(status)) {
        *_errno() = nt_status_to_errno(status);
        return -1;
    }

    // set on thread

    token.reset(h);

    status = NtSetInformationThread(NtCurrentThread(),
                                    THREAD_INFORMATION_CLASS::ImpersonationToken,
                                    &h, sizeof(h));
    if (!success(status)) {
        *_errno() = nt_status_to_errno(status);
        return -1;
    }

    return 0;
}

extern "C"
int setegid(gid_t gid) {
    nt_status status;
    HANDLE h;

    // FIXME - should be process-wide rather than per thread

    if (gid == getegid())
        return 0;

    // handle reverting to process token

    // FIXME - this also undoes a seteuid call
    if (gid == getgid()) {
        HANDLE h = 0;

        status = NtSetInformationThread(NtCurrentThread(), THREAD_INFORMATION_CLASS::ImpersonationToken,
                                        &h, sizeof(h));
        if (!success(status)) {
            *_errno() = nt_status_to_errno(status);
            return -1;
        }

        return 0;
    }

    // get setuid token from init
    auto token = get_setgid_token(gid);
    if (!token)
        return -1;

    // transform into impersonation token

    status = NtDuplicateToken(token.get(), TOKEN_IMPERSONATE, nullptr, true,
                              TOKEN_TYPE::Impersonation, &h);
    if (!success(status)) {
        *_errno() = nt_status_to_errno(status);
        return -1;
    }

    // set on thread

    token.reset(h);

    status = NtSetInformationThread(NtCurrentThread(),
                                    THREAD_INFORMATION_CLASS::ImpersonationToken,
                                    &h, sizeof(h));
    if (!success(status)) {
        *_errno() = nt_status_to_errno(status);
        return -1;
    }

    return 0;
}

extern "C"
int setresuid(uid_t ruid, uid_t euid, uid_t suid) {
    auto cur_uid = getuid();
    auto cur_euid = geteuid();

    if (ruid == (uid_t)-1)
        ruid = cur_uid;

    if (euid == (uid_t)-1)
        euid = cur_euid;

    if (suid == (uid_t)-1)
        suid = cur_uid;

    if (ruid != suid) {
        *_errno() = EINVAL;
        return -1;
    }

    if (ruid == euid)
        return setuid(ruid);
    else if (ruid == cur_uid) {
        if (euid == cur_euid)
            return 0;
        else
            return seteuid(euid);
    } else {
        // FIXME
        *_errno() = EINVAL;
        return -1;
    }
}

extern "C"
int setresgid(gid_t rgid, gid_t egid, gid_t sgid) {
    auto cur_gid = getgid();
    auto cur_egid = getegid();

    if (rgid == (gid_t)-1)
        rgid = cur_gid;

    if (egid == (gid_t)-1)
        egid = cur_egid;

    if (sgid == (gid_t)-1)
        sgid = cur_gid;

    if (rgid != sgid) {
        *_errno() = EINVAL;
        return -1;
    }

    if (rgid == egid)
        return setgid(rgid);
    else if (rgid == cur_gid) {
        if (egid == cur_egid)
            return 0;
        else
            return setegid(egid);
    } else {
        // FIXME
        *_errno() = EINVAL;
        return -1;
    }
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

extern "C"
int setgroups(size_t size, const gid_t* list) {
    nt_status status;
    sockaddr_un un;
    unique_fd sock;
    unique_ptr<uint8_t[]> buf;
    uint8_t reply[PAGE_SIZE];
    MOXNOX_SOCKET_RECVMSG p;
    iovec vec;
    size_t bytes, num_handles;
    HANDLE h;
    IO_STATUS_BLOCK iosb;
    unique_handle token;
    PROCESS_ACCESS_TOKEN pat;

    if (!check_privilege(tcb_privilege)) {
        *_errno() = EPERM;
        return -1;
    }

    un.sun_family = AF_UNIX;
    strcpy(un.sun_path, SECCTL_SOCKET_PATH);

    if (auto fd = socket(AF_UNIX, SOCK_SEQPACKET, 0); fd < 0)
        return -1;
    else
        sock.reset(fd);

    if (connect(sock.get(), (sockaddr*)&un, sizeof(un)))
        return -1;

    auto reqlen = offsetof(setgroups_request, groups) + (sizeof(gid_t) * size);

    buf.reset(new uint8_t[reqlen]);
    if (!buf) {
        *_errno() = ENOMEM;
        return -1;
    }

    auto& req = *(setgroups_request*)buf.get();

    req.type = secctl_type::setgroups_request;
    req.count = size;

    for (size_t i = 0; i < size; i++) {
        req.groups[i] = list[i];
    }

    if (auto ret = send(sock.get(), (char*)&req, (int)reqlen, 0); ret < 0)
        return -1;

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
    p.handles = &h;

    auto sockh = _get_osfhandle(sock.get());
    if (sockh == -1)
        return -1;

    while (true) {
        status = NtDeviceIoControlFile((HANDLE)sockh, 0, nullptr, nullptr, &iosb,
                                       IOCTL_MOXNOX_SOCKET_RECVMSG, &p,
                                       sizeof(MOXNOX_SOCKET_RECVMSG), nullptr, 0);
        if ((status == nt_status::USER_APC && bytes == 0) || status == nt_status::ALERTED)
            continue;
        else if (!success(status)) {
            *_errno() = nt_status_to_errno(status);
            return -1;
        }

        break;
    }

    if (bytes < sizeof(secctl_msg)) {
        *_errno() = EINVAL;
        return -1;
    }

    auto& msg = *(secctl_msg*)reply;

    if (num_handles > 0)
        token = unique_handle{h};

    if (msg.type != secctl_type::login_reply_success) {
        *_errno() = EINVAL;
        return -1;
    }

    // set on process

    pat.Token = token.get();
    pat.Thread = 0;

    status = NtSetInformationProcess(NtCurrentProcess(),
                                     PROCESS_INFORMATION_CLASS::AccessToken,
                                     &pat, sizeof(pat));
    if (!success(status)) {
        *_errno() = nt_status_to_errno(status);
        return -1;
    }

    return 0;
}

extern "C"
int getgrouplist(const char* user, gid_t group, gid_t* groups, int* ngroups) {
    sockaddr_un un;
    unique_fd sock;
    getgrent_request req;
    uint8_t reply[PAGE_SIZE];
    string_view svuser = user;
    size_t num_groups = 0;
    bool have_pg = false;

    un.sun_family = AF_UNIX;
    strcpy(un.sun_path, SECCTL_SOCKET_PATH);

    if (auto fd = socket(AF_UNIX, SOCK_SEQPACKET, 0); fd < 0)
        return -1;
    else
        sock.reset(fd);

    if (connect(sock.get(), (sockaddr*)&un, sizeof(un)))
        return -1;

    req.type = secctl_type::getgrent_request;
    req.gid = 0;

    while (true) {
        if (auto ret = send(sock.get(), (char*)&req, (int)sizeof(req), 0); ret < 0)
            return -1;

        auto bytes = recv(sock.get(), (char*)reply, sizeof(reply), 0);
        if (bytes < 0)
            return -1;

        if ((size_t)bytes < sizeof(secctl_msg)) {
            *_errno() = EIO;
            return -1;
        }

        auto& msg = *(secctl_msg*)reply;

        if (msg.type != secctl_type::getgrent_reply) {
            *_errno() = EIO;
            return -1;
        }

        auto& msg2 = *(getgrent_reply*)reply;

        if ((size_t)bytes < offsetof(getgrent_reply, buf)) {
            *_errno() = EIO;
            return -1;
        }

        if ((size_t)bytes < offsetof(getgrent_reply, buf) + msg2.name_len) {
            *_errno() = EIO;
            return -1;
        }

        auto reply_name = string_view(msg2.buf, msg2.name_len);
        auto reply_members = string_view(msg2.buf + msg2.name_len, bytes - offsetof(getgrent_reply, buf) - msg2.name_len);

        if (reply_name.empty()) // no such group
            break;

        auto m = reply_members;

        for (size_t i = 0; i < msg2.num_members; i++) {
            string_view name;

            auto zero = m.find('\0');

            if (zero == string_view::npos)
                name = m;
            else {
                name = string_view(m.data(), zero);
                m = string_view(m.data() + zero + 1, m.size() - zero - 1);
            }

            if (name == svuser) {
                if ((int)num_groups < *ngroups)
                    groups[num_groups] = msg2.gid;

                num_groups++;

                if (msg2.gid == group)
                    have_pg = true;
            }
        }

        req.gid = msg2.gid + 1;
    }

    if (!have_pg) {
        if ((int)num_groups < *ngroups)
            groups[num_groups] = group;

        num_groups++;
    }

    if ((int)num_groups > *ngroups) {
        *ngroups = (int)num_groups;
        return -1;
    }

    *ngroups = (int)num_groups;

    return (int)num_groups;
}

extern "C"
int initgroups(const char* user, gid_t group) {
    int ngroups = 0;
    unique_ptr<gid_t[]> groups;

    if (!check_privilege(tcb_privilege)) {
        *_errno() = EPERM;
        return -1;
    }

    getgrouplist(user, group, nullptr, &ngroups);

    while (true) {
        auto orig_ngroups = ngroups;

        groups.reset(new gid_t[ngroups]);
        if (!groups) {
            *_errno() = ENOMEM;
            return -1;
        }

        auto ret = getgrouplist(user, group, groups.get(), &ngroups);

        if (ngroups > orig_ngroups)
            continue;

        if (ret == -1)
            return -1;

        break;
    }

    return setgroups(ngroups, groups.get());
}
