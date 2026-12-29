module;

#include <sys/types.h>
#include <string.h>
#include <optional>
#include <string_view>

export module secctl;

import nt;

using namespace std;

export {

constexpr char SECCTL_SOCKET_PATH[] = "/run/secctl";

constexpr auto UID_NOBODY = (uid_t)-2;
constexpr auto GID_NOBODY = (gid_t)-2;
constexpr SID_IDENTIFIER_AUTHORITY SID_AUTH = { 0, 0, 0, 0, 0, 22 };

constexpr LUID create_token_privilege = { 2, 0 };
constexpr LUID tcb_privilege = { 7, 0 };
constexpr LUID system_time_privilege = { 12, 0 };
constexpr LUID backup_privilege = { 17, 0 };
constexpr LUID restore_privilege = { 18, 0 };
constexpr LUID shutdown_privilege = { 19, 0 };
constexpr LUID debug_privilege = { 20, 0 };
constexpr LUID create_global_privilege = { 30, 0 };

constexpr LUID logon_privilege = {1, 0x4d784e78};
constexpr LUID trace_privilege = {2, 0x4d784e78};
constexpr LUID mount_privilege = {3, 0x4d784e78};

struct MAX_SID {
    uint8_t Revision;
    uint8_t SubAuthorityCount;
    SID_IDENTIFIER_AUTHORITY IdentifierAuthority;
    uint32_t SubAuthority[SID_MAX_SUB_AUTHORITIES];
};

constexpr MAX_SID uid_to_sid(uid_t uid) {
    return MAX_SID{ 1, 2, SID_AUTH, { 1, uid } }; // S-1-22-1-x
}

size_t sid_length(const SID& sid) {
    return offsetof(SID, SubAuthority) + (sid.SubAuthorityCount * sizeof(uint32_t));
}

size_t sid_length(const MAX_SID& sid) {
    return sid_length(*(SID*)&sid);
}

bool sid_equal(SID& sid1, SID& sid2) {
    auto len1 = sid_length(sid1);
    auto len2 = sid_length(sid2);

    if (len1 != len2)
        return false;

    return !memcmp(&sid1, &sid2, len1);
}


bool sid_equal(MAX_SID& sid1, SID& sid2) {
    return sid_equal(*(SID*)&sid1, sid2);
}

bool sid_equal(SID& sid1, MAX_SID& sid2) {
    return sid_equal(sid1, *(SID*)&sid2);
}

bool sid_equal(MAX_SID& sid1, MAX_SID& sid2) {
    return sid_equal(*(SID*)&sid1, *(SID*)&sid2);
}

constexpr uid_t sid_to_uid(const SID& sid) {
    // S-1-22-1-x
    if (sid.Revision == 1 && sid.SubAuthorityCount == 2 &&
        sid.IdentifierAuthority.Value[0] == SID_AUTH.Value[0] &&
        sid.IdentifierAuthority.Value[1] == SID_AUTH.Value[1] &&
        sid.IdentifierAuthority.Value[2] == SID_AUTH.Value[2] &&
        sid.IdentifierAuthority.Value[3] == SID_AUTH.Value[3] &&
        sid.IdentifierAuthority.Value[4] == SID_AUTH.Value[4] &&
        sid.IdentifierAuthority.Value[5] == SID_AUTH.Value[5] &&
        sid.SubAuthority[0] == 1) {
        return (uid_t)sid.SubAuthority[1];
    }

    return UID_NOBODY;
}

constexpr MAX_SID gid_to_sid(gid_t gid) {
    return MAX_SID{ 1, 2, SID_AUTH, { 2, gid } }; // S-1-22-2-x
}

constexpr gid_t sid_to_gid(const SID& sid) {
    // S-1-22-2-x
    if (sid.Revision == 1 && sid.SubAuthorityCount == 2 &&
        sid.IdentifierAuthority.Value[0] == SID_AUTH.Value[0] &&
        sid.IdentifierAuthority.Value[1] == SID_AUTH.Value[1] &&
        sid.IdentifierAuthority.Value[2] == SID_AUTH.Value[2] &&
        sid.IdentifierAuthority.Value[3] == SID_AUTH.Value[3] &&
        sid.IdentifierAuthority.Value[4] == SID_AUTH.Value[4] &&
        sid.IdentifierAuthority.Value[5] == SID_AUTH.Value[5] &&
        sid.SubAuthority[0] == 2) {
        return (gid_t)sid.SubAuthority[1];
    }

    return GID_NOBODY;
}

constexpr optional<LUID> lookup_privilege(string_view sv) {
    if (sv == "create_token")
        return create_token_privilege;
    else if (sv == "tcb")
        return tcb_privilege;
    else if (sv == "system_time")
        return system_time_privilege;
    else if (sv == "backup")
        return backup_privilege;
    else if (sv == "restore")
        return restore_privilege;
    else if (sv == "shutdown")
        return shutdown_privilege;
    else if (sv == "debug")
        return debug_privilege;
    else if (sv == "logon")
        return logon_privilege;
    else if (sv == "trace")
        return trace_privilege;
    else if (sv == "mount")
        return mount_privilege;
    else if (sv == "create_global")
        return create_global_privilege;

    return nullopt;
}

constexpr string_view privilege_to_string_view(const LUID& priv) {
    if (priv == create_token_privilege)
        return "create_token";
    else if (priv == tcb_privilege)
        return "tcb";
    else if (priv == system_time_privilege)
        return "system_time";
    else if (priv == backup_privilege)
        return "backup";
    else if (priv == restore_privilege)
        return "restore";
    else if (priv == shutdown_privilege)
        return "shutdown";
    else if (priv == debug_privilege)
        return "debug";
    else if (priv == create_global_privilege)
        return "create_global";
    else if (priv == logon_privilege)
        return "logon";
    else if (priv == trace_privilege)
        return "trace";
    else if (priv == mount_privilege)
        return "mount";

    return "";
}

enum class secctl_type {
    error,
    getpwnam_request,
    getpwnam_reply,
    getpwuid_request,
    getpwuid_reply,
    getpwent_request,
    getpwent_reply,
    getgrnam_request,
    getgrnam_reply,
    getgrgid_request,
    getgrgid_reply,
    getgrent_request,
    getgrent_reply,
    login_request,
    login_reply_incorrect_password,
    login_reply_success,
    login_request_without_password,
    setuid_request,
    setgid_request,
    setgroups_request,
    adduser_request,
    adduser_reply,
    deluser_request,
    deluser_reply,
    change_password_request,
    change_password_reply_incorrect_password,
    change_password_reply_success,
    change_others_password_request,
    addgroup_request,
    addgroup_reply,
    delgroup_request,
    delgroup_reply,
    add_user_to_group_request,
    add_user_to_group_reply,
    remove_user_from_group_request,
    remove_user_from_group_reply,
};

struct secctl_msg {
    secctl_type type;
};

struct getpwnam_request : secctl_msg {
    size_t name_len;
    char name[];
};

struct getpwnam_reply : secctl_msg {
    uid_t uid;
    gid_t gid;
    size_t name_len;
    size_t dir_len;
    size_t shell_len;
    char buf[];
};

struct getpwuid_request : secctl_msg {
    uid_t uid;
};

struct getpwuid_reply : secctl_msg {
    gid_t gid;
    size_t name_len;
    size_t dir_len;
    size_t shell_len;
    char buf[];
};

struct getpwent_request : secctl_msg {
    uid_t uid;
};

struct getpwent_reply : secctl_msg {
    uid_t uid;
    gid_t gid;
    size_t name_len;
    size_t dir_len;
    size_t shell_len;
    char buf[];
};

struct getgrnam_request : secctl_msg {
    size_t name_len;
    char name[];
};

struct getgrnam_reply : secctl_msg {
    gid_t gid;
    size_t name_len;
    size_t num_members;
    char buf[];
};

struct getgrgid_request : secctl_msg {
    gid_t gid;
};

struct getgrgid_reply : secctl_msg {
    size_t name_len;
    size_t num_members;
    char buf[];
};

struct getgrent_request : secctl_msg {
    gid_t gid;
};

struct getgrent_reply : secctl_msg {
    gid_t gid;
    size_t name_len;
    size_t num_members;
    char buf[];
};

struct login_request : secctl_msg {
    uid_t uid;
    char password[];
};

struct login_reply_incorrect_password : secctl_msg {
};

struct login_reply_success : secctl_msg {
};

struct login_request_without_password : secctl_msg {
    uid_t uid;
};

struct setuid_request : secctl_msg {
    uid_t uid;
};

struct setgid_request : secctl_msg {
    gid_t gid;
};

struct setgroups_request : secctl_msg {
    size_t count;
    gid_t groups[];
};

struct adduser_request : secctl_msg {
    uid_t uid;
    gid_t gid;
    size_t name_len;
    size_t dir_len;
    size_t shell_len;
    char buf[];
};

struct adduser_reply : secctl_msg {
    uid_t uid;
};

struct deluser_request : secctl_msg {
    uid_t uid;
};

struct deluser_reply : secctl_msg {
};

struct change_password_request : secctl_msg {
    size_t old_len;
    size_t new_len;
    char buf[];
};

struct change_password_reply_incorrect_password : secctl_msg {
};

struct change_password_reply_success : secctl_msg {
};

struct change_others_password_request : secctl_msg {
    uid_t uid;
    size_t len;
    char buf[];
};

struct addgroup_request : secctl_msg {
    gid_t gid;
    size_t name_len;
    char buf[];
};

struct addgroup_reply : secctl_msg {
    gid_t gid;
};

struct delgroup_request : secctl_msg {
    gid_t gid;
};

struct delgroup_reply : secctl_msg {
};

struct add_user_to_group_request : secctl_msg {
    uid_t uid;
    gid_t gid;
};

struct add_user_to_group_reply : secctl_msg {
};

struct remove_user_from_group_request : secctl_msg {
    uid_t uid;
    gid_t gid;
};

struct remove_user_from_group_reply : secctl_msg {
};

}
