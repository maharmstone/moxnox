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
#include <set>
#include <utility>
#include <optional>

module init;

import nt;
import print;
import unique_fd;
import pagesize;
import secctl;
import moxnox_ioctls;
import ucrtbase;

#undef errno
import errno;

using namespace std;

static const uid_t MIN_USER_UID = 1000;
static const uid_t MAX_USER_UID = 100000;

static const gid_t MIN_USER_GID = 1000;
static const gid_t MAX_USER_GID = 100000;

struct out_msg {
    out_msg(unique_ptr<uint8_t[]>& data, size_t len) : data(move(data)), len(len) { }
    out_msg(unique_ptr<uint8_t[]>& data, size_t len, unique_handle& h) : data(move(data)), len(len), h(move(h)) { }

    unique_ptr<uint8_t[]> data;
    size_t len;
    unique_handle h;
};

struct client {
    client(int fd) : fd(fd) { }

    unique_fd fd;
    list<out_msg> out;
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

    c.out.emplace_back(replybuf, len);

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

    c.out.emplace_back(replybuf, len);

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

    c.out.emplace_back(replybuf, len);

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

    c.out.emplace_back(replybuf, len);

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

    c.out.emplace_back(replybuf, len);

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

    c.out.emplace_back(replybuf, len);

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

static bool check_privilege(HANDLE token, const LUID& priv) {
    nt_status status;
    uint32_t retlen;
    unique_ptr<uint8_t[]> privsbuf;

    status = NtQueryInformationToken(token, TOKEN_INFORMATION_CLASS::Privileges,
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

    status = NtQueryInformationToken(token, TOKEN_INFORMATION_CLASS::Privileges,
                                     &privs, retlen, &retlen);
    if (!success(status)) {
        print_stderr("NtQueryInformationToken returned {}\n", status);
        return false;
    }

    for (size_t i = 0; i < privs.PrivilegeCount; i++) {
        if (privs.Privileges[i].Luid.LowPart == priv.LowPart &&
            privs.Privileges[i].Luid.HighPart == priv.HighPart) {
            return true;
        }
    }

    return false;
}

static bool operator<(const LUID& luid1, const LUID& luid2) {
    if (luid1.HighPart < luid2.HighPart)
        return true;

    if (luid1.HighPart > luid2.HighPart)
        return false;

    return luid1.LowPart < luid2.LowPart;
}

static bool handle_login(client& c, span<const uint8_t> buf, secctl_type type) {
    nt_status status;
    LUID auth_id = { 0, 0 };
    LARGE_INTEGER exp_time;
    unique_handle token;
    TOKEN_SOURCE source;
    TOKEN_USER user;
    unique_ptr<char[]> pwdbuf;
    unique_ptr<uint8_t[]> tgbuf;
    unique_ptr<MAX_SID[]> sidsbuf;
    TOKEN_PRIMARY_GROUP primary_group;
    MAX_SID user_sid, group_sid;
    unique_ptr<uint8_t[]> replybuf;
    unique_ptr<uint8_t[]> privsbuf;
    unique_handle caller_token;
    set<LUID> privset;
    optional<reference_wrapper<::user>> u;

    {
        HANDLE h;
        int len = sizeof(h);

        if (getsockopt(c.fd.get(), SOL_SOCKET, SO_MN_GET_TOKEN, &h, &len))
            return false;

        caller_token.reset(h);
    }

    switch (type) {
        case secctl_type::login_request: {
            // FIXME - make sure passwords can't be snooped from memory

            if (!check_privilege(caller_token.get(), logon_privilege) && !check_privilege(caller_token.get(), tcb_privilege))
                return false;

            if (buf.size() < sizeof(login_request))
                return false;

            auto& req = *(login_request*)buf.data();
            auto password = string_view(req.password, buf.size() - offsetof(login_request, password));

            pwdbuf.reset(new char[password.size() + 1]);
            if (!pwdbuf)
                return false;

            memcpy(pwdbuf.get(), password.data(), password.size());
            pwdbuf[password.size()] = 0;

            user_sid = uid_to_sid(req.uid);

            break;
        }

        case secctl_type::login_request_without_password: {
            if (!check_privilege(caller_token.get(), tcb_privilege))
                return false;

            if (buf.size() < sizeof(login_request_without_password))
                return false;

            auto& req = *(login_request_without_password*)buf.data();

            user_sid = uid_to_sid(req.uid);

            break;
        }

        case secctl_type::setuid_request: {
            if (!check_privilege(caller_token.get(), tcb_privilege))
                return false;

            if (buf.size() < sizeof(setuid_request))
                return false;

            auto& req = *(setuid_request*)buf.data();

            user_sid = uid_to_sid(req.uid);

            break;
        }

        case secctl_type::setgid_request: {
            uint32_t retlen;

            struct {
                TOKEN_USER user;
                MAX_SID sid;
            } userbuf;

            if (!check_privilege(caller_token.get(), tcb_privilege))
                return false;

            if (buf.size() < sizeof(setgid_request))
                return false;

            auto& req = *(setgid_request*)buf.data();

            status = NtQueryInformationToken(caller_token.get(),
                                             TOKEN_INFORMATION_CLASS::User,
                                             &userbuf, sizeof(userbuf), &retlen);
            if (!success(status))
                return false;

            memcpy(&user_sid, userbuf.user.User.Sid, sid_length(*userbuf.user.User.Sid));

            group_sid = gid_to_sid(req.gid);

            break;
        }

        case secctl_type::setgroups_request: {
            uint32_t retlen;

            struct {
                TOKEN_USER user;
                MAX_SID sid;
            } userbuf;

            if (!check_privilege(caller_token.get(), tcb_privilege))
                return false;

            if (buf.size() < offsetof(setgroups_request, groups))
                return false;

            auto& req = *(setgroups_request*)buf.data();

            size_t max_groups = (buf.size() - offsetof(setgroups_request, groups)) / sizeof(gid_t);

            if (req.count > max_groups)
                return false;

            status = NtQueryInformationToken(caller_token.get(),
                                             TOKEN_INFORMATION_CLASS::User,
                                             &userbuf, sizeof(userbuf), &retlen);
            if (!success(status))
                return false;

            memcpy(&user_sid, userbuf.user.User.Sid, sid_length(*userbuf.user.User.Sid));

            break;
        }

        default:
            unreachable();
    }

    {
        auto req_uid = sid_to_uid(*(SID*)&user_sid);

        if (req_uid != UID_NOBODY) {
            auto it = users.find(req_uid);
            if (it != users.end())
                u = it->second;
        }
    }

    if (type == secctl_type::login_request) {
        if (!u.has_value())
            return false;

        auto hash = crypt(pwdbuf.get(), u->get().password.c_str());

        if (!hash || strcmp(hash, u->get().password.c_str())) {
            replybuf.reset(new uint8_t[sizeof(login_reply_incorrect_password)]);
            if (!replybuf)
                return false;

            auto& reply = *(login_reply_incorrect_password*)replybuf.get();

            reply.type = secctl_type::login_reply_incorrect_password;

            c.out.emplace_back(replybuf, sizeof(login_reply_incorrect_password));

            return true;
        }
    }

    exp_time.QuadPart = 0;

    user.User.Sid = (SID*)&user_sid;
    user.User.Attributes = 0;

    if (type == secctl_type::setuid_request) {
        uint32_t retlen;

        struct {
            TOKEN_PRIMARY_GROUP pg;
            MAX_SID sid;
        } pgbuf;

        // get groups from current token

        status = NtQueryInformationToken(caller_token.get(),
                                         TOKEN_INFORMATION_CLASS::Groups,
                                         nullptr, 0, &retlen);
        if (status != nt_status::BUFFER_TOO_SMALL)
            return false;

        tgbuf.reset(new uint8_t[retlen]);
        if (!tgbuf)
            return false;

        status = NtQueryInformationToken(caller_token.get(),
                                         TOKEN_INFORMATION_CLASS::Groups,
                                         tgbuf.get(), retlen, &retlen);
        if (!success(status))
            return false;

        // get group privileges

        auto& tg = *(TOKEN_GROUPS*)tgbuf.get();

        for (size_t i = 0; i < tg.GroupCount; i++) {
            auto gid = sid_to_gid(*tg.Groups[i].Sid);

            if (gid == GID_NOBODY)
                continue;

            auto it = groups.find(gid);

            if (it == groups.end())
                continue;

            auto& g = it->second;

            for (const auto& p : g.privs) {
                privset.insert(p);
            }
        }

        // get primary group

        status = NtQueryInformationToken(caller_token.get(),
                                         TOKEN_INFORMATION_CLASS::PrimaryGroup,
                                         &pgbuf, sizeof(pgbuf), &retlen);
        if (!success(status))
            return false;

        memcpy(&group_sid, pgbuf.pg.PrimaryGroup, sid_length(*pgbuf.pg.PrimaryGroup));
    } else if (type == secctl_type::setgid_request) {
        uint32_t retlen;

        // get groups from current token

        status = NtQueryInformationToken(caller_token.get(),
                                         TOKEN_INFORMATION_CLASS::Groups,
                                         nullptr, 0, &retlen);
        if (status != nt_status::BUFFER_TOO_SMALL)
            return false;

        tgbuf.reset(new uint8_t[retlen]);
        if (!tgbuf)
            return false;

        status = NtQueryInformationToken(caller_token.get(),
                                         TOKEN_INFORMATION_CLASS::Groups,
                                         tgbuf.get(), retlen, &retlen);
        if (!success(status))
            return false;

        // if primary group not already a group, add to the end

        bool pg_already_there = false;

        {
            auto& tg = *(TOKEN_GROUPS*)tgbuf.get();

            for (size_t i = 0; i < tg.GroupCount; i++) {
                if (sid_equal(*tg.Groups[i].Sid, group_sid)) {
                    pg_already_there = true;
                    break;
                }
            }
        }

        if (!pg_already_there) {
            unique_ptr<uint8_t[]> tgbuf2;

            auto& oldtg = *(TOKEN_GROUPS*)tgbuf.get();
            size_t len = offsetof(TOKEN_GROUPS, Groups) + (oldtg.GroupCount * sizeof(SID_AND_ATTRIBUTES));

            for (size_t i = 0; i < oldtg.GroupCount; i++) {
                len += sid_length(*oldtg.Groups[i].Sid);
            }

            len += sizeof(SID_AND_ATTRIBUTES);

            tgbuf2.reset(new uint8_t[len]);
            if (!tgbuf2)
                return false;

            auto& tg = *(TOKEN_GROUPS*)tgbuf2.get();

            tg.GroupCount = oldtg.GroupCount + 1;

            auto ptr = (uint8_t*)&tg + offsetof(TOKEN_GROUPS, Groups) + (tg.GroupCount * sizeof(SID_AND_ATTRIBUTES));

            for (size_t i = 0; i < oldtg.GroupCount; i++) {
                auto sidlen = sid_length(*oldtg.Groups[i].Sid);

                memcpy(ptr, oldtg.Groups[i].Sid, sidlen);
                tg.Groups[i].Sid = (SID*)ptr;

                tg.Groups[i].Attributes = oldtg.Groups[i].Attributes;

                ptr += sidlen;
            }

            tg.Groups[tg.GroupCount - 1].Sid = (SID*)&group_sid;
            tg.Groups[tg.GroupCount - 1].Attributes = 0;

            swap(tgbuf, tgbuf2);
        }

        // privileges

        auto& tg = *(TOKEN_GROUPS*)tgbuf.get();

        for (size_t i = 0; i < tg.GroupCount; i++) {
            auto gid = sid_to_gid(*tg.Groups[i].Sid);

            if (gid == GID_NOBODY)
                continue;

            auto it = groups.find(gid);

            if (it == groups.end())
                continue;

            auto& g = it->second;

            for (const auto& p : g.privs) {
                privset.insert(p);
            }
        }
    } else if (type == secctl_type::setgroups_request) {
        uint32_t retlen;
        set<gid_t> gids;

        struct {
            TOKEN_PRIMARY_GROUP pg;
            MAX_SID sid;
        } pgbuf;

        // get primary group

        status = NtQueryInformationToken(caller_token.get(),
                                         TOKEN_INFORMATION_CLASS::PrimaryGroup,
                                         &pgbuf, sizeof(pgbuf), &retlen);
        if (!success(status))
            return false;

        if (sid_to_gid(*pgbuf.pg.PrimaryGroup) == GID_NOBODY) // FIXME - allow non-representable PG SIDs
            return false;

        memcpy(&group_sid, pgbuf.pg.PrimaryGroup, sid_length(*pgbuf.pg.PrimaryGroup));

        // prepare TOKEN_GROUPS

        auto& req = *(setgroups_request*)buf.data();

        for (size_t i = 0; i < req.count; i++) {
            gids.insert(req.groups[i]);
        }

        gids.insert(sid_to_gid(*pgbuf.pg.PrimaryGroup));

        tgbuf.reset(new uint8_t[offsetof(TOKEN_GROUPS, Groups) + (sizeof(SID_AND_ATTRIBUTES) * gids.size())]);
        if (!tgbuf)
            return false;

        auto& tg = *(TOKEN_GROUPS*)tgbuf.get();

        tg.GroupCount = (uint32_t)gids.size();

        if (!gids.empty()) {
            sidsbuf.reset(new MAX_SID[gids.size()]);
            if (!sidsbuf)
                return false;

            size_t i = 0;
            for (auto g : gids) {
                sidsbuf[i] = gid_to_sid(g);

                tg.Groups[i].Sid = (SID*)&sidsbuf[i];
                tg.Groups[i].Attributes = 0;

                i++;
            }
        }

        // privileges

        for (size_t i = 0; i < tg.GroupCount; i++) {
            auto gid = sid_to_gid(*tg.Groups[i].Sid);

            if (gid == GID_NOBODY)
                continue;

            auto it = groups.find(gid);

            if (it == groups.end())
                continue;

            auto& g = it->second;

            for (const auto& p : g.privs) {
                privset.insert(p);
            }
        }
    } else {
        if (!u.has_value()) {
            group_sid = gid_to_sid(GID_NOBODY);

            tgbuf.reset(new uint8_t[offsetof(TOKEN_GROUPS, Groups) + sizeof(SID_AND_ATTRIBUTES)]);
            if (!tgbuf)
                return false;

            auto& tg = *(TOKEN_GROUPS*)tgbuf.get();

            tg.GroupCount = 1;
            tg.Groups[0].Sid = (SID*)&group_sid;
            tg.Groups[0].Attributes = 0;
        } else {
            group_sid = gid_to_sid(u->get().gid);

            tgbuf.reset(new uint8_t[offsetof(TOKEN_GROUPS, Groups) + (u->get().groups.size() * sizeof(SID_AND_ATTRIBUTES))]);
            if (!tgbuf)
                return false;

            auto& tg = *(TOKEN_GROUPS*)tgbuf.get();

            tg.GroupCount = (uint32_t)u->get().groups.size();

            if (tg.GroupCount != 0) {
                sidsbuf.reset(new MAX_SID[tg.GroupCount]);
                if (!sidsbuf)
                    return false;
            }

            for (size_t i = 0; i < u->get().groups.size(); i++) {
                sidsbuf[i] = gid_to_sid(u->get().groups[i]);

                tg.Groups[i].Sid = (SID*)&sidsbuf[i];
                tg.Groups[i].Attributes = 0;
            }

            for (auto gid : u->get().groups) {
                auto& g = groups.find(gid)->second;

                for (const auto& p : g.privs) {
                    privset.insert(p);
                }
            }
        }
    }

    primary_group.PrimaryGroup = (SID*)&group_sid;

    if (u.has_value()) {
        for (const auto& p : u->get().privs) {
            privset.insert(p);
        }
    }

    privsbuf.reset(new uint8_t[offsetof(TOKEN_PRIVILEGES, Privileges) + (privset.size() * sizeof(LUID_AND_ATTRIBUTES))]);
    if (!privsbuf)
        return false;

    auto& privs = *(TOKEN_PRIVILEGES*)privsbuf.get();

    privs.PrivilegeCount = (uint32_t)privset.size();

    auto* laa = &privs.Privileges[0];

    for (const auto& p : privset) {
        laa->Luid = p;
        laa->Attributes = 0;
        laa++;
    }

    strcpy(source.SourceName, "Moxnox");
    source.SourceIdentifier = { 0, 0 };

    {
        HANDLE h;

        status = NtCreateToken(&h,
                               TOKEN_ASSIGN_PRIMARY | TOKEN_QUERY | TOKEN_QUERY_SOURCE |
                               TOKEN_DUPLICATE | TOKEN_IMPERSONATE,
                               nullptr, TOKEN_TYPE::Primary, &auth_id, &exp_time,
                               &user, (TOKEN_GROUPS*)tgbuf.get(), &privs, nullptr,
                               &primary_group, nullptr, &source);
        if (!success(status))
            return false;

        token = unique_handle{h};
    }

    replybuf.reset(new uint8_t[sizeof(login_reply_success)]);
    if (!replybuf)
        return false;

    auto& reply = *(login_reply_success*)replybuf.get();

    reply.type = secctl_type::login_reply_success;

    c.out.emplace_back(replybuf, sizeof(login_reply_success), token);

    return true;
}

static bool send_adduser_reply(client& c, uid_t uid) {
    unique_ptr<uint8_t[]> replybuf;

    replybuf.reset(new uint8_t[sizeof(adduser_reply)]);
    if (!replybuf)
        return false;

    auto& reply = *(adduser_reply*)replybuf.get();

    reply.type = secctl_type::adduser_reply;
    reply.uid = uid;

    c.out.emplace_back(replybuf, sizeof(adduser_reply));

    return true;
}

static bool flush_config() {
    nt_status status;
    OBJECT_ATTRIBUTES oa;
    IO_STATUS_BLOCK iosb;
    UNICODE_STRING us;
    unique_handle file, main_file;

    static const u16string_view config_file = u"/etc/config";
    static const u16string_view config_file_new = u"/etc/config.new";
    static const u16string_view config_file_backup = u"/etc/config.backup";

    auto data = config_json.dump(4, ' ', false, json::error_handler_t::replace);

    us.Length = us.MaximumLength = (uint16_t)(config_file_new.size() * sizeof(char16_t));
    us.Buffer = (char16_t*)config_file_new.data();

    memset(&oa, 0, sizeof(oa));
    oa.Length = sizeof(OBJECT_ATTRIBUTES);
    oa.ObjectName = &us;

    // create new file

    {
        HANDLE h;

        status = NtCreateFile(&h, FILE_WRITE_DATA | DELETE | SYNCHRONIZE, &oa,
                              &iosb, nullptr, 0, 0, FILE_OVERWRITE_IF,
                              FILE_SYNCHRONOUS_IO_ALERT, nullptr, 0);
        if (!success(status)) {
            print_stderr("NtCreateFile returned {} for {}\n", status,
                         config_file_new);
            return false;
        }

        file.reset(h);
    }

    // write into new file

    auto sv = string_view(data);

    while (!sv.empty()) {
        status = NtWriteFile(file.get(), 0, nullptr, nullptr, &iosb, sv.data(),
                             (uint32_t)sv.size(), nullptr, nullptr);
        if (!success(status)) {
            print_stderr("NtWriteFile returned {} while writing to {}\n",
                         status, config_file_new);
            return false;
        }

        if (iosb.Information == sv.size())
            break;

        sv = string_view(sv.data() + iosb.Information,
                         sv.size() - iosb.Information);
    }

    // FIXME - fsync

    // open existing file

    us.Length = us.MaximumLength = (uint16_t)(config_file.size() * sizeof(char16_t));
    us.Buffer = (char16_t*)config_file.data();

    {
        HANDLE h;

        status = NtCreateFile(&h, DELETE, &oa, &iosb, nullptr, 0, 0, FILE_OPEN,
                              0, nullptr, 0);
        if (!success(status)) {
            print_stderr("NtCreateFile returned {} for {}\n", status,
                         config_file);
            return false;
        }

        main_file.reset(h);
    }

    // rename /etc/config to /etc/config.backup

    {
        unique_ptr<uint8_t[]> buf;

        auto len = offsetof(FILE_RENAME_INFORMATION, FileName) + (config_file_backup.size() * sizeof(char16_t));

        buf.reset(new uint8_t[len]);
        if (!buf) {
            print_stderr("new failed\n");
            return false;
        }

        auto& fri = *(FILE_RENAME_INFORMATION*)buf.get();

        fri.ReplaceIfExists = true;
        fri.RootDirectory = 0;
        fri.FileNameLength = (uint32_t)(config_file_backup.size() * sizeof(char16_t));
        memcpy(fri.FileName, config_file_backup.data(),
               config_file_backup.size() * sizeof(char16_t));

        status = NtSetInformationFile(main_file.get(), &iosb, &fri, (uint32_t)len,
                                      FILE_INFORMATION_CLASS::RenameInformation);
        if (!success(status)) {
            print_stderr("NtSetInformationFile returned {} when renaming {} to {}\n",
                         status, config_file, config_file_backup);
            return false;
        }
    }

    main_file.reset();

    // rename /etc/config.new to /etc/config

    {
        unique_ptr<uint8_t[]> buf;

        auto len = offsetof(FILE_RENAME_INFORMATION, FileName) + (config_file.size() * sizeof(char16_t));

        buf.reset(new uint8_t[len]);
        if (!buf) {
            print_stderr("new failed\n");
            return false;
        }

        auto& fri = *(FILE_RENAME_INFORMATION*)buf.get();

        fri.ReplaceIfExists = true;
        fri.RootDirectory = 0;
        fri.FileNameLength = (uint32_t)(config_file.size() * sizeof(char16_t));
        memcpy(fri.FileName, config_file.data(),
               config_file.size() * sizeof(char16_t));

        status = NtSetInformationFile(file.get(), &iosb, &fri, (uint32_t)len,
                                      FILE_INFORMATION_CLASS::RenameInformation);
        if (!success(status)) {
            print_stderr("NtSetInformationFile returned {} when renaming {} to {}\n",
                         status, config_file_new, config_file);
            return false;
        }
    }

    return true;
}

static bool is_valid_utf8(string_view s) {
    for (size_t i = 0; i < s.size(); i++) {
        if ((uint8_t)s[i] < 0x80)
            continue;

        if ((s[i] & 0xe0) == 0xc0) {
            if (s.size() <= i + 1)
                return false;

            if ((s[i + 1] & 0xc0) != 0x80)
                return false;

            char32_t cp = ((s[i] & 0x1f) << 6) | (s[i + 1] & 0x3f);

            if (cp < 0x80)
                return false;

            i++;
        } else if ((s[i] & 0xf0) == 0xe0) {
            if (s.size() <= i + 2)
                return false;

            if ((s[i + 1] & 0xc0) != 0x80)
                return false;

            if ((s[i + 2] & 0xc0) != 0x80)
                return false;

            char32_t cp = ((s[i] & 0xf) << 12) | ((s[i + 1] & 0x3f) << 6) | (s[i + 2] & 0x3f);

            if ((cp >= 0xd800 && cp <= 0xdfff) || cp < 0x800)
                return false;

            i += 2;
        } else if ((s[i] & 0xf8) == 0xf0) {
            if (s.size() <= i + 3)
                return false;

            if ((s[i + 1] & 0xc0) != 0x80)
                return false;

            if ((s[i + 2] & 0xc0) != 0x80)
                return false;

            if ((s[i + 3] & 0xc0) != 0x80)
                return false;

            char32_t cp = ((s[i] & 0x7) << 18) | ((s[i + 1] & 0x3f) << 12) | ((s[i + 2] & 0x3f) << 6) | (s[i + 3] & 0x3f);

            if (cp < 0x10000 || cp >= 0x110000)
                return false;

            i += 3;
        } else
            return false;
    }

    return true;
}

static bool handle_adduser(client& c, span<const uint8_t> buf) {
    unique_handle caller_token;
    user u;

    {
        HANDLE h;
        int len = sizeof(h);

        if (getsockopt(c.fd.get(), SOL_SOCKET, SO_MN_GET_TOKEN, &h, &len))
            return false;

        caller_token.reset(h);
    }

    if (!check_privilege(caller_token.get(), tcb_privilege))
        return false;

    if (buf.size() < offsetof(adduser_request, buf))
        return false;

    auto& req = *(adduser_request*)buf.data();

    if (req.name_len > buf.size() - offsetof(adduser_request, buf))
        return false;

    if (req.dir_len > buf.size() - offsetof(adduser_request, buf) - req.name_len)
        return false;

    if (req.shell_len > buf.size() - offsetof(adduser_request, buf) - req.name_len - req.dir_len)
        return false;

    auto uid = req.uid;
    auto name = string_view(req.buf, req.name_len);
    auto dir = string_view(req.buf + req.name_len, req.dir_len);
    auto shell = string_view(req.buf + req.name_len + req.dir_len, req.shell_len);

    if (name.empty())
        return false;

    if (!is_valid_utf8(name) || !is_valid_utf8(dir) || !is_valid_utf8(shell))
        return false;

    if (uid != 0) {
        // check uid not already assigned

        if (users.find(uid) != users.end())
            return false;

        if (uid == 4294967295)
            return false;
    } else {
        // find next free entry

        uid = MIN_USER_UID;

        for (auto it = users.lower_bound(MIN_USER_UID); it != users.end(); it++) {
            if (it->first > uid)
                break;

            if (uid == MAX_USER_UID)
                return false;

            uid++;
        }
    }

    auto it = groups.find(req.gid);
    if (it == groups.end())
        return false;

    auto& g = it->second;

    // check name not duplicate
    if (user_lookup.find(name) != user_lookup.end())
        return false;

    u.name = name;
    u.dir = dir;
    u.shell = shell;
    u.gid = req.gid;
    u.groups.push_back(req.gid);

    users.emplace(uid, move(u));

    user_lookup.emplace(name, uid);

    g.members.push_back(uid);

    // update config_json

    json user_json = {
        {"dir", dir},
        {"group", g.name},
        {"name", name},
        {"shell", shell},
        {"uid", uid}
    };

    config_json["users"].push_back(user_json);

    for (auto& ug : config_json["groups"]) {
        if (ug["gid"] == req.gid) {
            ug["members"].push_back(name);
            break;
        }
    }

    if (!flush_config())
        return false;

    return send_adduser_reply(c, uid);
}

static bool send_deluser_reply(client& c) {
    unique_ptr<uint8_t[]> replybuf;

    replybuf.reset(new uint8_t[sizeof(deluser_reply)]);
    if (!replybuf)
        return false;

    auto& reply = *(deluser_reply*)replybuf.get();

    reply.type = secctl_type::deluser_reply;

    c.out.emplace_back(replybuf, sizeof(deluser_reply));

    return true;
}

static bool flush_secrets() {
    nt_status status;
    OBJECT_ATTRIBUTES oa;
    IO_STATUS_BLOCK iosb;
    UNICODE_STRING us;
    unique_handle file, main_file;

    static const u16string_view secrets_file = u"/etc/secrets";
    static const u16string_view secrets_file_new = u"/etc/secrets.new";
    static const u16string_view secrets_file_backup = u"/etc/secrets.backup";

    auto data = secrets_json.dump(4, ' ', false, json::error_handler_t::replace);

    us.Length = us.MaximumLength = (uint16_t)(secrets_file_new.size() * sizeof(char16_t));
    us.Buffer = (char16_t*)secrets_file_new.data();

    memset(&oa, 0, sizeof(oa));
    oa.Length = sizeof(OBJECT_ATTRIBUTES);
    oa.ObjectName = &us;

    // create new file

    {
        HANDLE h;

        status = NtCreateFile(&h, FILE_WRITE_DATA | DELETE | SYNCHRONIZE | WRITE_DAC,
                              &oa, &iosb, nullptr, 0, 0, FILE_OVERWRITE_IF,
                              FILE_SYNCHRONOUS_IO_ALERT, nullptr, 0);
        if (!success(status)) {
            print_stderr("NtCreateFile returned {} for {}\n", status,
                         secrets_file_new);
            return false;
        }

        file.reset(h);
    }

    {
        uint32_t v = 0600;

        status = NtSetInformationFile(file.get(), &iosb, &v, sizeof(v),
                                      FILE_INFORMATION_CLASS::MoxnoxFchmod);
        if (!success(status)) {
            print_stderr("NtSetInformationFile with MoxnoxFchmod returned {} for {}\n",
                         status, secrets_file_new);
            return false;
        }
    }

    // write into new file

    auto sv = string_view(data);

    while (!sv.empty()) {
        status = NtWriteFile(file.get(), 0, nullptr, nullptr, &iosb, sv.data(),
                             (uint32_t)sv.size(), nullptr, nullptr);
        if (!success(status)) {
            print_stderr("NtWriteFile returned {} while writing to {}\n",
                         status, secrets_file_new);
            return false;
        }

        if (iosb.Information == sv.size())
            break;

        sv = string_view(sv.data() + iosb.Information,
                         sv.size() - iosb.Information);
    }

    // FIXME - fsync

    // open existing file

    us.Length = us.MaximumLength = (uint16_t)(secrets_file.size() * sizeof(char16_t));
    us.Buffer = (char16_t*)secrets_file.data();

    {
        HANDLE h;

        status = NtCreateFile(&h, DELETE, &oa, &iosb, nullptr, 0, 0, FILE_OPEN,
                              0, nullptr, 0);
        if (!success(status)) {
            print_stderr("NtCreateFile returned {} for {}\n", status,
                         secrets_file);
            return false;
        }

        main_file.reset(h);
    }

    // rename /etc/secrets to /etc/secrets.backup

    {
        unique_ptr<uint8_t[]> buf;

        auto len = offsetof(FILE_RENAME_INFORMATION, FileName) + (secrets_file_backup.size() * sizeof(char16_t));

        buf.reset(new uint8_t[len]);
        if (!buf) {
            print_stderr("new failed\n");
            return false;
        }

        auto& fri = *(FILE_RENAME_INFORMATION*)buf.get();

        fri.ReplaceIfExists = true;
        fri.RootDirectory = 0;
        fri.FileNameLength = (uint32_t)(secrets_file_backup.size() * sizeof(char16_t));
        memcpy(fri.FileName, secrets_file_backup.data(),
               secrets_file_backup.size() * sizeof(char16_t));

        status = NtSetInformationFile(main_file.get(), &iosb, &fri, (uint32_t)len,
                                      FILE_INFORMATION_CLASS::RenameInformation);
        if (!success(status)) {
            print_stderr("NtSetInformationFile returned {} when renaming {} to {}\n",
                         status, secrets_file, secrets_file_backup);
            return false;
        }
    }

    main_file.reset();

    // rename /etc/secrets.new to /etc/secrets

    {
        unique_ptr<uint8_t[]> buf;

        auto len = offsetof(FILE_RENAME_INFORMATION, FileName) + (secrets_file.size() * sizeof(char16_t));

        buf.reset(new uint8_t[len]);
        if (!buf) {
            print_stderr("new failed\n");
            return false;
        }

        auto& fri = *(FILE_RENAME_INFORMATION*)buf.get();

        fri.ReplaceIfExists = true;
        fri.RootDirectory = 0;
        fri.FileNameLength = (uint32_t)(secrets_file.size() * sizeof(char16_t));
        memcpy(fri.FileName, secrets_file.data(),
               secrets_file.size() * sizeof(char16_t));

        status = NtSetInformationFile(file.get(), &iosb, &fri, (uint32_t)len,
                                      FILE_INFORMATION_CLASS::RenameInformation);
        if (!success(status)) {
            print_stderr("NtSetInformationFile returned {} when renaming {} to {}\n",
                         status, secrets_file_new, secrets_file);
            return false;
        }
    }

    return true;
}

static bool handle_deluser(client& c, span<const uint8_t> buf) {
    unique_handle caller_token;

    {
        HANDLE h;
        int len = sizeof(h);

        if (getsockopt(c.fd.get(), SOL_SOCKET, SO_MN_GET_TOKEN, &h, &len))
            return false;

        caller_token.reset(h);
    }

    if (!check_privilege(caller_token.get(), tcb_privilege))
        return false;

    if (buf.size() < sizeof(deluser_request))
        return false;

    auto& req = *(deluser_request*)buf.data();

    // don't allow root to be deleted
    if (req.uid == 0)
        return false;

    auto it = users.find(req.uid);
    if (it == users.end())
        return false;

    auto& u = it->second;

    // remove from group members

    for (auto gid : u.groups) {
        auto& g = groups.find(gid)->second;

        erase_if(g.members, [&](uid_t uid) { return uid == req.uid; });
    }

    // remove from user_lookup

    user_lookup.erase(u.name);

    // remove from members in group JSON

    for (auto& gj : config_json["groups"]) {
        auto gid = (gid_t)gj["gid"];

        bool found = false;
        for (auto gid2 : u.groups) {
            if (gid2 == gid) {
                found = true;
                break;
            }
        }

        if (found) {
            auto& m = gj["members"];

            for (auto it = m.begin(); it != m.end(); it++) {
                if ((string)*it == u.name) {
                    m.erase(it);
                    break;
                }
            }
        }
    }

    // remove from users in JSON

    auto& uj = config_json["users"];
    for (auto it = uj.begin(); it != uj.end(); it++) {
        auto& j = *it;

        if ((uid_t)j["uid"] == req.uid) {
            uj.erase(it);
            break;
        }
    }

    if (auto pj = secrets_json.find("passwords"); pj != secrets_json.end()) {
        if (auto j = pj->find(u.name); j != pj->end()) {
            pj->erase(j);

            if (!flush_secrets())
                return false;
        }
    }

    users.erase(req.uid);

    if (!flush_config())
        return false;

    return send_deluser_reply(c);
}

static bool send_change_password_reply_success(client& c) {
    unique_ptr<uint8_t[]> replybuf;

    replybuf.reset(new uint8_t[sizeof(change_password_reply_success)]);
    if (!replybuf)
        return false;

    auto& reply = *(change_password_reply_success*)replybuf.get();

    reply.type = secctl_type::change_password_reply_success;

    c.out.emplace_back(replybuf, sizeof(change_password_reply_success));

    return true;
}

static bool send_change_password_reply_incorrect_password(client& c) {
    unique_ptr<uint8_t[]> replybuf;

    replybuf.reset(new uint8_t[sizeof(change_password_reply_incorrect_password)]);
    if (!replybuf)
        return false;

    auto& reply = *(change_password_reply_incorrect_password*)replybuf.get();

    reply.type = secctl_type::change_password_reply_incorrect_password;

    c.out.emplace_back(replybuf, sizeof(change_password_reply_incorrect_password));

    return true;
}

static string gen_crypt_setting() {
    char buf[16];
    string salt;

    static const char chars[] = "./0123456789abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ";

    if (getentropy(buf, sizeof(buf)))
        return "";

    salt.reserve(sizeof(buf));

    for (size_t i = 0; i < sizeof(buf); i++) {
        salt += chars[buf[i] & 0x3f];
    }

    return "$6$" + salt;
}

static bool handle_change_password(client& c, span<const uint8_t> buf) {
    nt_status status;
    unique_handle caller_token;
    uint32_t retlen;
    uid_t uid;

    struct {
        TOKEN_USER user;
        MAX_SID sid;
    } userbuf;

    if (buf.size() < offsetof(change_password_request, buf))
        return false;

    auto& req = *(change_password_request*)buf.data();

    if (buf.size() - offsetof(change_password_request, buf) < req.old_len)
        return false;

    if (buf.size() - offsetof(change_password_request, buf) - req.old_len < req.new_len)
        return false;

    auto old_pass = string_view(req.buf, req.old_len);
    auto new_pass = string_view(req.buf + req.old_len, req.new_len);

    {
        HANDLE h;
        int len = sizeof(h);

        if (getsockopt(c.fd.get(), SOL_SOCKET, SO_MN_GET_TOKEN, &h, &len))
            return false;

        caller_token.reset(h);
    }

    status = NtQueryInformationToken(caller_token.get(),
                                     TOKEN_INFORMATION_CLASS::User,
                                     &userbuf, sizeof(userbuf), &retlen);
    if (!success(status))
        return false;

    uid = sid_to_uid(*userbuf.user.User.Sid);

    if (uid == UID_NOBODY)
        return false;

    auto it = users.find(uid);
    if (it == users.end())
        return false;

    auto& u = it->second;

    // check old password

    if (u.password.empty())
        return send_change_password_reply_incorrect_password(c);

    {
        string s{old_pass};
        auto hash = crypt(s.c_str(), u.password.c_str());

        if (!hash || strcmp(hash, u.password.c_str()))
            return send_change_password_reply_incorrect_password(c);
    }

    // set new password

    {
        string s{new_pass};
        auto setting = gen_crypt_setting();

        if (setting.empty())
            return false;

        auto hash = crypt(s.c_str(), setting.c_str());

        if (!hash)
            return false;

        u.password = hash;
    }

    secrets_json["passwords"][u.name] = u.password;

    if (!flush_secrets())
        return false;

    return send_change_password_reply_success(c);
}

static bool handle_change_others_password(client& c, span<const uint8_t> buf) {
    unique_handle caller_token;

    {
        HANDLE h;
        int len = sizeof(h);

        if (getsockopt(c.fd.get(), SOL_SOCKET, SO_MN_GET_TOKEN, &h, &len))
            return false;

        caller_token.reset(h);
    }

    // FIXME - handle clearing a user's password in order to lock the account?

    if (!check_privilege(caller_token.get(), tcb_privilege))
        return false;

    if (buf.size() < offsetof(change_others_password_request, buf))
        return false;

    auto& req = *(change_others_password_request*)buf.data();

    if (buf.size() - offsetof(change_others_password_request, buf) < req.len)
        return false;

    auto pass = string_view(req.buf, req.len);

    if (req.uid == UID_NOBODY)
        return false;

    auto it = users.find(req.uid);
    if (it == users.end())
        return false;

    auto& u = it->second;

    // set new password

    {
        string s{pass};
        auto setting = gen_crypt_setting();

        if (setting.empty())
            return false;

        auto hash = crypt(s.c_str(), setting.c_str());

        if (!hash)
            return false;

        u.password = hash;
    }

    if (secrets_json.find("passwords") == secrets_json.end())
        secrets_json.push_back({"passwords", json::object()});

    auto& pj = *secrets_json.find("passwords");

    pj[u.name] = u.password;

    if (!flush_secrets())
        return false;

    return send_change_password_reply_success(c);
}

static bool send_addgroup_reply(client& c, gid_t gid) {
    unique_ptr<uint8_t[]> replybuf;

    replybuf.reset(new uint8_t[sizeof(addgroup_reply)]);
    if (!replybuf)
        return false;

    auto& reply = *(addgroup_reply*)replybuf.get();

    reply.type = secctl_type::addgroup_reply;
    reply.gid = gid;

    c.out.emplace_back(replybuf, sizeof(addgroup_reply));

    return true;
}

static bool handle_addgroup(client& c, span<const uint8_t> buf) {
    unique_handle caller_token;
    group g;

    {
        HANDLE h;
        int len = sizeof(h);

        if (getsockopt(c.fd.get(), SOL_SOCKET, SO_MN_GET_TOKEN, &h, &len))
            return false;

        caller_token.reset(h);
    }

    if (!check_privilege(caller_token.get(), tcb_privilege))
        return false;

    if (buf.size() < offsetof(addgroup_request, buf))
        return false;

    auto& req = *(addgroup_request*)buf.data();

    if (req.name_len > buf.size() - offsetof(addgroup_request, buf))
        return false;

    auto gid = req.gid;
    auto name = string_view(req.buf, req.name_len);

    if (name.empty())
        return false;

    if (!is_valid_utf8(name))
        return false;

    if (gid != 0) {
        // check gid not already assigned

        if (groups.find(gid) != groups.end())
            return false;

        if (gid == 4294967295)
            return false;
    } else {
        // find next free entry

        gid = MIN_USER_GID;

        for (auto it = groups.lower_bound(MIN_USER_GID); it != groups.end(); it++) {
            if (it->first > gid)
                break;

            if (gid == MAX_USER_GID)
                return false;

            gid++;
        }
    }

    // check name not duplicate
    if (group_lookup.find(name) != group_lookup.end())
        return false;

    g.name = name;

    groups.emplace(gid, move(g));

    group_lookup.emplace(name, gid);

    // update config_json

    json group_json = {
        {"members", json::array()},
        {"name", name},
        {"gid", gid}
    };

    config_json["groups"].push_back(group_json);

    if (!flush_config())
        return false;

    return send_addgroup_reply(c, gid);
}

static bool send_delgroup_reply(client& c) {
    unique_ptr<uint8_t[]> replybuf;

    replybuf.reset(new uint8_t[sizeof(delgroup_reply)]);
    if (!replybuf)
        return false;

    auto& reply = *(delgroup_reply*)replybuf.get();

    reply.type = secctl_type::delgroup_reply;

    c.out.emplace_back(replybuf, sizeof(delgroup_reply));

    return true;
}

static bool handle_delgroup(client& c, span<const uint8_t> buf) {
    unique_handle caller_token;

    {
        HANDLE h;
        int len = sizeof(h);

        if (getsockopt(c.fd.get(), SOL_SOCKET, SO_MN_GET_TOKEN, &h, &len))
            return false;

        caller_token.reset(h);
    }

    if (!check_privilege(caller_token.get(), tcb_privilege))
        return false;

    if (buf.size() < sizeof(delgroup_request))
        return false;

    auto& req = *(delgroup_request*)buf.data();

    auto it = groups.find(req.gid);
    if (it == groups.end())
        return false;

    auto& g = it->second;

    // don't allow if a user's primary group

    for (auto uid : g.members) {
        auto& u = users.find(uid)->second;

        if (u.gid == req.gid)
            return false;
    }

    // removing from users

    for (auto uid : g.members) {
        auto& u = users.find(uid)->second;

        erase_if(u.groups, [&](gid_t gid) { return gid == req.gid; });
    }

    // remove from group_lookup

    group_lookup.erase(g.name);

    // remove from groups in JSON

    auto& gj = config_json["groups"];
    for (auto it = gj.begin(); it != gj.end(); it++) {
        auto& j = *it;

        if ((gid_t)j["gid"] == req.gid) {
            gj.erase(it);
            break;
        }
    }

    groups.erase(req.gid);

    if (!flush_config())
        return false;

    return send_delgroup_reply(c);
}

static bool send_add_user_to_group_reply(client& c) {
    unique_ptr<uint8_t[]> replybuf;

    replybuf.reset(new uint8_t[sizeof(add_user_to_group_reply)]);
    if (!replybuf)
        return false;

    auto& reply = *(add_user_to_group_reply*)replybuf.get();

    reply.type = secctl_type::add_user_to_group_reply;

    c.out.emplace_back(replybuf, sizeof(add_user_to_group_reply));

    return true;
}

static bool handle_add_user_to_group(client& c, span<const uint8_t> buf) {
    unique_handle caller_token;

    {
        HANDLE h;
        int len = sizeof(h);

        if (getsockopt(c.fd.get(), SOL_SOCKET, SO_MN_GET_TOKEN, &h, &len))
            return false;

        caller_token.reset(h);
    }

    if (!check_privilege(caller_token.get(), tcb_privilege))
        return false;

    if (buf.size() < sizeof(add_user_to_group_request))
        return false;

    auto& req = *(add_user_to_group_request*)buf.data();

    auto it = groups.find(req.gid);
    if (it == groups.end())
        return false;

    auto& g = it->second;

    auto it2 = users.find(req.uid);
    if (it2 == users.end())
        return false;

    auto& u = it2->second;

    for (auto gid : u.groups) {
        if (gid == req.gid)
            return false;
    }

    u.groups.push_back(req.gid);
    g.members.push_back(req.uid);

    for (auto& ug : config_json["groups"]) {
        if (ug["gid"] == req.gid) {
            ug["members"].push_back(u.name);
            break;
        }
    }

    if (!flush_config())
        return false;

    return send_add_user_to_group_reply(c);
}

static bool send_remove_user_from_group_reply(client& c) {
    unique_ptr<uint8_t[]> replybuf;

    replybuf.reset(new uint8_t[sizeof(remove_user_from_group_reply)]);
    if (!replybuf)
        return false;

    auto& reply = *(remove_user_from_group_reply*)replybuf.get();

    reply.type = secctl_type::remove_user_from_group_reply;

    c.out.emplace_back(replybuf, sizeof(remove_user_from_group_reply));

    return true;
}

static bool handle_remove_user_from_group(client& c, span<const uint8_t> buf) {
    unique_handle caller_token;

    {
        HANDLE h;
        int len = sizeof(h);

        if (getsockopt(c.fd.get(), SOL_SOCKET, SO_MN_GET_TOKEN, &h, &len))
            return false;

        caller_token.reset(h);
    }

    if (!check_privilege(caller_token.get(), tcb_privilege))
        return false;

    if (buf.size() < sizeof(remove_user_from_group_request))
        return false;

    auto& req = *(remove_user_from_group_request*)buf.data();

    auto it = groups.find(req.gid);
    if (it == groups.end())
        return false;

    auto& g = it->second;

    auto it2 = users.find(req.uid);
    if (it2 == users.end())
        return false;

    auto& u = it2->second;

    bool found = false;
    for (auto uid : g.members) {
        if (uid == req.uid) {
            found = true;
            break;
        }
    }

    if (!found)
        return false;

    if (u.gid == req.gid)
        return false;

    for (auto it = u.groups.begin(); it != u.groups.end(); it++) {
        if (*it == req.gid) {
            u.groups.erase(it);
            break;
        }
    }

    for (auto it = g.members.begin(); it != g.members.end(); it++) {
        if (*it == req.uid) {
            g.members.erase(it);
            break;
        }
    }

    for (auto& ug : config_json["groups"]) {
        if (ug["gid"] == req.gid) {
            auto& mem = ug["members"];

            for (auto it = mem.begin(); it != mem.end(); it++) {
                if (*it == u.name) {
                    mem.erase(it);
                    break;
                }
            }

            break;
        }
    }

    if (!flush_config())
        return false;

    return send_remove_user_from_group_reply(c);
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

    c.out.emplace_back(replybuf, sizeof(secctl_msg));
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

                            case login_request:
                            case login_request_without_password:
                            case setuid_request:
                            case setgid_request:
                            case setgroups_request:
                                okay = handle_login(c, span(buf, (size_t)ret),
                                                    msg.type);
                                break;

                            case adduser_request:
                                okay = handle_adduser(c, span(buf, (size_t)ret));
                                break;

                            case deluser_request:
                                okay = handle_deluser(c, span(buf, (size_t)ret));
                                break;

                            case change_password_request:
                                okay = handle_change_password(c, span(buf, (size_t)ret));
                                break;

                            case change_others_password_request:
                                okay = handle_change_others_password(c, span(buf, (size_t)ret));
                                break;

                            case addgroup_request:
                                okay = handle_addgroup(c, span(buf, (size_t)ret));
                                break;

                            case delgroup_request:
                                okay = handle_delgroup(c, span(buf, (size_t)ret));
                                break;

                            case add_user_to_group_request:
                                okay = handle_add_user_to_group(c, span(buf, (size_t)ret));
                                break;

                            case remove_user_from_group_request:
                                okay = handle_remove_user_from_group(c, span(buf, (size_t)ret));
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
                    if (c.out.front().h) {
                        size_t sent_bytes = 0;
                        iovec vec;
                        nt_status status;
                        IO_STATUS_BLOCK iosb;
                        alignas(MOXNOX_SOCKET_SENDMSG) uint8_t buf[offsetof(MOXNOX_SOCKET_SENDMSG, handles) + sizeof(HANDLE)];

                        auto& p = *(MOXNOX_SOCKET_SENDMSG*)buf;

                        vec.iov_base = c.out.front().data.get();
                        vec.iov_len = c.out.front().len;

                        p.vec = &vec;
                        p.vec_count = 1;
                        p.flags = 0;
                        p.to = nullptr;
                        p.tolen = 0;
                        p.sent_bytes = &sent_bytes;
                        p.num_handles = 1;
                        p.handles[0] = c.out.front().h.get();

                        auto h = _get_osfhandle(c.fd.get());
                        if (h == -1)
                            break;

                        status = NtDeviceIoControlFile((HANDLE)h, 0, nullptr, nullptr, &iosb,
                                                       IOCTL_MOXNOX_SOCKET_SENDMSG, &p,
                                                       (uint32_t)(offsetof(MOXNOX_SOCKET_SENDMSG, handles) + sizeof(HANDLE)),
                                                       nullptr, 0);
                        if (!success(status)) {
                            if (status == nt_status::CANT_WAIT)
                                break;

                            print_stderr("IOCTL_MOXNOX_SOCKET_SENDMSG returned {}\n",
                                        status);

                            pfds[i].revents |= POLLHUP; // so we drop the FD
                            break;
                        }
                    } else {
                        auto ret = send(c.fd.get(), (char*)c.out.front().data.get(),
                                        (int)c.out.front().len, 0);
                        if (ret < 0) {
                            if (*_errno() == EAGAIN)
                                break;

                            print_stderr("send failed (errno {})\n",
                                        errno_to_string_view(*_errno()));

                            pfds[i].revents |= POLLHUP; // so we drop the FD
                            break;
                        }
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
