module;

#include <stdint.h>
#include <string.h>
#include <optional>
#include <string_view>
#include <span>
#include <mutex>
#include "trace.h"

module token;

import nt;
import print;
import thread;
import handle;
import trace;
import bsod;
import mem;
import config;
import secctl;

using namespace std;

static void print_sid_and_attributes(const SID_AND_ATTRIBUTES& saa) {
    print("[");

    if (saa.Sid)
        print("{}", *saa.Sid);
    else
        print("NULL");

    print(", {:x}]", saa.Attributes);
}

static void print_access_mask(ACCESS_MASK access_mask) {
    static constexpr pair<ACCESS_MASK, string_view> values[] = {
        { TOKEN_ASSIGN_PRIMARY, "TOKEN_ASSIGN_PRIMARY" },
        { TOKEN_DUPLICATE, "TOKEN_DUPLICATE" },
        { TOKEN_IMPERSONATE, "TOKEN_IMPERSONATE" },
        { TOKEN_QUERY, "TOKEN_QUERY" },
        { TOKEN_QUERY_SOURCE, "TOKEN_QUERY_SOURCE" },
        { TOKEN_ADJUST_PRIVILEGES, "TOKEN_ADJUST_PRIVILEGES" },
        { TOKEN_ADJUST_GROUPS, "TOKEN_ADJUST_GROUPS" },
        { TOKEN_ADJUST_DEFAULT, "TOKEN_ADJUST_DEFAULT" },
        { TOKEN_ADJUST_SESSIONID, "TOKEN_ADJUST_SESSIONID" },
        { DELETE, "DELETE" },
        { READ_CONTROL, "READ_CONTROL" },
        { WRITE_DAC, "WRITE_DAC" },
        { WRITE_OWNER, "WRITE_OWNER" },
        { SYNCHRONIZE, "SYNCHRONIZE" },
        { ACCESS_SYSTEM_SECURITY, "ACCESS_SYSTEM_SECURITY" },
        { MAXIMUM_ALLOWED, "MAXIMUM_ALLOWED" },
        { GENERIC_ALL, "GENERIC_ALL" },
        { GENERIC_EXECUTE, "GENERIC_EXECUTE" },
        { GENERIC_WRITE, "GENERIC_WRITE" },
        { GENERIC_READ, "GENERIC_READ" },
    };

    bool first = true;

    for (auto& v : values) {
        if ((access_mask & v.first) == v.first) {
            access_mask &= ~v.first;

            if (!first)
                print(" | ");

            print("{}", v.second);
            first = false;
        }
    }

    if (access_mask != 0) {
        if (!first)
            print(" | ");

        print("{:x}", access_mask);
    }

    if (first && access_mask == 0)
        print("0");
}

extern "C"
void trace_NtCreateToken(uintptr_t* args) {
    auto desired_access = (ACCESS_MASK)args[0];
    auto type = (TOKEN_TYPE)args[1];
    auto& auth_id = *(const LUID*)args[2];
    auto& exp_time = *(const LARGE_INTEGER*)args[3];
    auto& user = *(const TOKEN_USER*)args[4];
    auto& groups = *(const TOKEN_GROUPS*)args[5];
    auto& privileges = *(const TOKEN_PRIVILEGES*)args[6];
    auto owner = (const TOKEN_OWNER*)args[7];
    auto& primary_group = *(const TOKEN_PRIMARY_GROUP*)args[8];
    auto& source = *(const TOKEN_SOURCE*)args[9];

    start_deferred_print();

    print("NtCreateToken: desired_access = ");

    print_access_mask(desired_access);

    print(", type = {}, auth_id = {}, exp_time = {}, user = ", type, auth_id,
          exp_time.QuadPart);

    print_sid_and_attributes(user.User);

    print(", groups = [");

    for (uint32_t i = 0; i < groups.GroupCount; i++) {
        if (i != 0)
            print(", ");

        print_sid_and_attributes(groups.Groups[i]);
    }

    print("], privileges = [");

    for (uint32_t i = 0; i < privileges.PrivilegeCount; i++) {
        if (i != 0)
            print(", ");

        print("{}", privileges.Privileges[i]);
    }

    print("], owner = ");

    if (owner && owner->Owner)
        print("{}", *owner->Owner);
    else
        print("NULL");

    print(", primary_group = ");

    if (primary_group.PrimaryGroup)
        print("{}", *primary_group.PrimaryGroup);
    else
        print("NULL");

    print(", source = {}\n", source);

    end_deferred_print();
}

object_ref get_thread_token() {
    auto& t = *get_current_thread();

    if (!t.proc)
        return object_ref{};

    {
        lock_guard lock(t.token_lock);

        if (t.impersonation_token) {
            t.impersonation_token.get().acquire();
            return object_ref{t.impersonation_token.get()};
        }
    }

    auto& tk = t.proc->token;
    tk.acquire();

    return object_ref{tk};
}

bool check_privilege(const token& tk, const LUID& priv) {
    for (size_t i = 0; i < tk.num_privs; i++) {
        if (tk.privs[i].LowPart == priv.LowPart && tk.privs[i].HighPart == priv.HighPart)
            return true;
    }

    return false;
}

static bool is_valid_sid(const SID& sid) {
    return sid.Revision == 1 && sid.SubAuthorityCount <= SID_MAX_SUB_AUTHORITIES;
}

static size_t sid_length(const SID& sid) {
    return offsetof(SID, SubAuthority) + (sid.SubAuthorityCount * sizeof(uint32_t));
}

static size_t sid_length(const MAX_SID& sid) {
    return sid_length(*(SID*)&sid);
}

bool sid_equal(SID& sid1, SID& sid2) {
    auto len1 = sid_length(sid1);
    auto len2 = sid_length(sid2);

    if (len1 != len2)
        return false;

    return !memcmp(&sid1, &sid2, len1);
}

extern "C"
nt_status NtCreateToken(HANDLE* token_handle, ACCESS_MASK desired_access,
                        const OBJECT_ATTRIBUTES* /*object_attributes*/,
                        TOKEN_TYPE type, const LUID* auth_id,
                        const LARGE_INTEGER* exp_time,
                        const TOKEN_USER* user, const TOKEN_GROUPS* groups,
                        const TOKEN_PRIVILEGES* privileges,
                        const TOKEN_OWNER* owner,
                        const TOKEN_PRIMARY_GROUP* primary_group,
                        const TOKEN_DEFAULT_DACL* /*default_dacl*/,
                        const TOKEN_SOURCE* source) {
    auto& t = *get_current_thread();
    nt_status status;
    handle_t h;
    bool found_primary = false;

    // FIXME - also trace default_dacl
    TRACE10("NtCreateToken", desired_access, type, auth_id, exp_time, user,
            groups, privileges, owner, primary_group, source);

    auto cur_token = get_thread_token();

    if (!cur_token)
        return nt_status::PRIVILEGE_NOT_HELD;

    if (!check_privilege(static_cast<token&>(cur_token.get()), create_token_privilege))
        return nt_status::PRIVILEGE_NOT_HELD;

    status = resolve_access_mask<token>(desired_access);
    if (!success(status))
        return status;

    switch (type) {
        case TOKEN_TYPE::Primary:
        case TOKEN_TYPE::Impersonation:
            break;

        default:
            return nt_status::INVALID_PARAMETER;
    }

    if (privileges->PrivilegeCount * sizeof(LUID) > PAGE_SIZE)
        return nt_status::INVALID_PARAMETER;

    if (!user->User.Sid || !is_valid_sid(*user->User.Sid))
        return nt_status::INVALID_PARAMETER;

    if (!primary_group->PrimaryGroup || !is_valid_sid(*primary_group->PrimaryGroup))
        return nt_status::INVALID_PARAMETER;

    auto tk = new token;
    if (!tk) {
        print("new failed\n");
        return nt_status::INSUFFICIENT_RESOURCES;
    }

    object_ref objref{*tk};

    tk->token_type = type;

    tk->num_privs = privileges->PrivilegeCount;

    if (tk->num_privs > 0) {
        tk->privs.reset(new LUID[tk->num_privs]);
        if (!tk->privs) {
            print("new failed\n");
            return nt_status::INSUFFICIENT_RESOURCES;
        }

        for (size_t i = 0; i < privileges->PrivilegeCount; i++) {
            tk->privs[i] = privileges->Privileges[i].Luid;
        }
    }

    memcpy(&tk->user, user->User.Sid, sid_length(*user->User.Sid));

    tk->num_groups = groups->GroupCount;

    if (tk->num_groups > 0) {
        tk->groups.reset(new MAX_SID[tk->num_groups]);
        if (!tk->groups) {
            print("new failed\n");
            return nt_status::INSUFFICIENT_RESOURCES;
        }

        for (size_t i = 0; i < groups->GroupCount; i++) {
            if (!groups->Groups[i].Sid || !is_valid_sid(*groups->Groups[i].Sid))
                return nt_status::INVALID_PARAMETER;

            memcpy(&tk->groups[i], groups->Groups[i].Sid,
                   sid_length(*groups->Groups[i].Sid));

            if (sid_equal(*groups->Groups[i].Sid, *primary_group->PrimaryGroup))
                found_primary = true;
        }

    }

    if (!found_primary)
        found_primary = sid_equal(*user->User.Sid, *primary_group->PrimaryGroup);

    if (!found_primary)
        return nt_status::INVALID_PRIMARY_GROUP;

    memcpy(&tk->primary_group, primary_group->PrimaryGroup,
           sid_length(*primary_group->PrimaryGroup));

    if (!owner || !owner->Owner)
        tk->owner = tk->user;
    else {
        bool valid_owner;

        if (!is_valid_sid(*owner->Owner))
            return nt_status::INVALID_PARAMETER;

        valid_owner = sid_equal(*user->User.Sid, *owner->Owner);

        if (!valid_owner) {
            for (size_t i = 0; i < tk->num_groups; i++) {
                if (sid_equal(*(SID*)&tk->groups[i], *owner->Owner)) {
                    valid_owner = true;
                    break;
                }
            }
        }

        if (!valid_owner)
            return nt_status::INVALID_OWNER;

        memcpy(&tk->owner, owner->Owner, sid_length(*owner->Owner));
    }

    status = t.proc->add_handle(*tk, desired_access, true, h);
    if (!success(status))
        return status;

    *token_handle = h;

    return nt_status::SUCCESS;
}

object_ref create_init_token() {
    static constexpr auto ROOT_SID = uid_to_sid(0);
    static constexpr auto ROOT_GROUP = gid_to_sid(0);

    auto tk = new token;
    if (!tk)
        bsod("failed to allocate token");

    tk->token_type = TOKEN_TYPE::Primary;

    tk->num_privs = 3;
    tk->privs.reset(new LUID[tk->num_privs]);
    if (!tk->privs)
        bsod("failed to allocate privileges in token");

    tk->privs[0] = create_token_privilege;
    tk->privs[1] = backup_privilege;
    tk->privs[2] = restore_privilege;

    tk->user = ROOT_SID;

    tk->num_groups = 1;
    tk->groups.reset(new MAX_SID[1]);
    if (!tk->groups)
        bsod("failed to allocate groups in token");

    tk->groups[0] = ROOT_GROUP;

    tk->primary_group = ROOT_GROUP;

    tk->owner = ROOT_SID;

    return object_ref{*tk};
}

extern "C"
void trace_NtQueryInformationToken(uintptr_t* args) {
    auto token_handle = (HANDLE)args[0];
    auto token_information_class = (TOKEN_INFORMATION_CLASS)args[1];
    auto token_information = (void*)args[2];
    auto token_information_length = (uint32_t)args[3];

    start_deferred_print();

    print("trace_NtQueryInformationToken: token_handle = ");
    print_handle(token_handle);
    print(", token_information_class = {}, token_information = {:x}, token_information_length = {}\n",
          token_information_class, (uintptr_t)token_information,
          token_information_length);

    end_deferred_print();
}

extern "C"
nt_status NtQueryInformationToken(HANDLE token_handle,
                                  TOKEN_INFORMATION_CLASS token_information_class,
                                  void* token_information,
                                  uint32_t token_information_length,
                                  uint32_t* return_length) {
    ACCESS_MASK access_mask;
    object_ref objref;
    nt_status status;

    TRACE4("NtQueryInformationToken", token_handle, token_information_class,
           token_information, token_information_length);

    status = deref_handle_check_returning_access(token_handle, object_type::token,
                                                 objref, access_mask);
    if (!success(status))
        return status;

    auto& tk = static_cast<token&>(objref.get());

    return tk.query_info(token_information_class,
                         span((uint8_t*)token_information, token_information_length),
                         *return_length, access_mask);
}

nt_status token::query_info(TOKEN_INFORMATION_CLASS info_class, span<uint8_t> buffer,
                            uint32_t& retlen, ACCESS_MASK access_mask) {
    switch (info_class) {
        case TOKEN_INFORMATION_CLASS::User: {
            auto len = sid_length(user);
            auto reqlen = (uint32_t)(sizeof(TOKEN_USER) + len);

            if (!(access_mask & TOKEN_QUERY))
                return nt_status::ACCESS_DENIED;

            if (buffer.size() < reqlen) {
                retlen = reqlen;
                return nt_status::BUFFER_TOO_SMALL;
            }

            auto& u = *(TOKEN_USER*)buffer.data();

            u.User.Sid = (SID*)(buffer.data() + sizeof(TOKEN_USER));
            u.User.Attributes = 0;

            memcpy(u.User.Sid, &user, len);
            retlen = reqlen;

            return nt_status::SUCCESS;
        }

        case TOKEN_INFORMATION_CLASS::Groups: {
            if (!(access_mask & TOKEN_QUERY))
                return nt_status::ACCESS_DENIED;

            auto reqlen = (uint32_t)(offsetof(TOKEN_GROUPS, Groups) + (sizeof(SID_AND_ATTRIBUTES) * num_groups));

            for (size_t i = 0; i < num_groups; i++) {
                reqlen += (uint32_t)sid_length(groups[i]);
            }

            if (buffer.size() < reqlen) {
                retlen = reqlen;
                return nt_status::BUFFER_TOO_SMALL;
            }

            auto& g = *(TOKEN_GROUPS*)buffer.data();

            g.GroupCount = (uint32_t)num_groups;

            auto ptr = buffer.data() + offsetof(TOKEN_GROUPS, Groups) + (sizeof(SID_AND_ATTRIBUTES) * num_groups);

            for (size_t i = 0; i < num_groups; i++) {
                g.Groups[i].Attributes = 0;
                g.Groups[i].Sid = (SID*)ptr;

                memcpy(ptr, &groups[i], sid_length(groups[i]));
                ptr += sid_length(groups[i]);
            }

            retlen = reqlen;

            return nt_status::SUCCESS;
        }

        case TOKEN_INFORMATION_CLASS::PrimaryGroup: {
            auto len = sid_length(primary_group);
            auto reqlen = (uint32_t)(sizeof(TOKEN_PRIMARY_GROUP) + len);

            if (!(access_mask & TOKEN_QUERY))
                return nt_status::ACCESS_DENIED;

            if (buffer.size() < reqlen) {
                retlen = reqlen;
                return nt_status::BUFFER_TOO_SMALL;
            }

            auto& pg = *(TOKEN_PRIMARY_GROUP*)buffer.data();

            pg.PrimaryGroup = (SID*)(buffer.data() + sizeof(TOKEN_PRIMARY_GROUP));

            memcpy(pg.PrimaryGroup, &primary_group, len);
            retlen = reqlen;

            return nt_status::SUCCESS;
        }

        case TOKEN_INFORMATION_CLASS::Owner: {
            auto len = sid_length(owner);
            auto reqlen = (uint32_t)(sizeof(TOKEN_OWNER) + len);

            if (!(access_mask & TOKEN_QUERY))
                return nt_status::ACCESS_DENIED;

            if (buffer.size() < reqlen) {
                retlen = reqlen;
                return nt_status::BUFFER_TOO_SMALL;
            }

            auto& o = *(TOKEN_OWNER*)buffer.data();

            o.Owner = (SID*)(buffer.data() + sizeof(TOKEN_OWNER));

            memcpy(o.Owner, &owner, len);
            retlen = reqlen;

            return nt_status::SUCCESS;
        }

        case TOKEN_INFORMATION_CLASS::Privileges: {
            auto reqlen = (uint32_t)(offsetof(TOKEN_PRIVILEGES, Privileges) + (num_privs * sizeof(LUID_AND_ATTRIBUTES)));

            if (!(access_mask & TOKEN_QUERY))
                return nt_status::ACCESS_DENIED;

            if (buffer.size() < reqlen) {
                retlen = reqlen;
                return nt_status::BUFFER_TOO_SMALL;
            }

            auto& p = *(TOKEN_PRIVILEGES*)buffer.data();

            p.PrivilegeCount = (uint32_t)num_privs;

            for (size_t i = 0; i < num_privs; i++) {
                p.Privileges[i].Luid = privs[i];
                p.Privileges[i].Attributes = 0;
            }

            retlen = reqlen;

            return nt_status::SUCCESS;
        }

        default:
            return nt_status::INVALID_INFO_CLASS;
    }
}

ACCESS_MASK token::get_maximum_access_mask() {
    auto cur_token = get_thread_token();
    auto& tk = static_cast<token&>(cur_token.get());

    if (!sid_equal(tk.user, user) && !check_privilege(tk, create_token_privilege))
        return READ_CONTROL | TOKEN_QUERY_SOURCE | TOKEN_QUERY;

    return valid_access_mask;
}

extern "C"
nt_status NtDuplicateToken(HANDLE existing_token, ACCESS_MASK desired_access,
                           const OBJECT_ATTRIBUTES* /*object_attributes*/,
                           bool effective_only, TOKEN_TYPE token_type,
                           HANDLE* new_token) {
    nt_status status;
    object_ref obj;
    ACCESS_MASK access_mask;

    // FIXME - impersonation level in object_attributes

    // effective_only is mistakenly called impersonation_level on Wine

    status = deref_handle_check_returning_access(existing_token, object_type::token,
                                                 obj, access_mask);
    if (!success(status))
        return status;

    if (!(access_mask & TOKEN_DUPLICATE))
        return nt_status::ACCESS_DENIED;

    auto& tk = static_cast<token&>(obj.get());

    return tk.duplicate(desired_access, effective_only, token_type, new_token,
                        access_mask);
}

static object_ref copy_token(token& orig) {
    auto tk = new token;
    if (!tk) {
        print("new failed\n");
        return {};
    }

    object_ref obj{*tk};

    tk->token_type = orig.token_type;
    tk->num_privs = orig.num_privs;
    tk->user = orig.user;
    tk->num_groups = orig.num_groups;
    tk->primary_group = orig.primary_group;
    tk->owner = orig.owner;

    if (tk->num_privs != 0) {
        tk->privs.reset(new LUID[tk->num_privs]);
        if (!tk->privs) {
            print("new failed\n");
            return {};
        }

        memcpy(tk->privs.get(), orig.privs.get(), tk->num_privs * sizeof(LUID));
    }

    if (tk->num_groups != 0) {
        tk->groups.reset(new MAX_SID[tk->num_groups]);
        if (!tk->groups) {
            print("new failed\n");
            return {};
        }

        memcpy(tk->groups.get(), orig.groups.get(),
               tk->num_groups * sizeof(MAX_SID));
    }

    return obj;
}

nt_status token::duplicate(ACCESS_MASK desired_access, bool /*effective_only*/,
                           TOKEN_TYPE token_type, HANDLE* new_token,
                           ACCESS_MASK access_mask) {
    auto& t = *get_current_thread();
    bool maximum_allowed = false;
    nt_status status;

    // FIXME - effective_only

    if (desired_access & MAXIMUM_ALLOWED) {
        maximum_allowed = true;
        desired_access &= ~MAXIMUM_ALLOWED;
    }

    status = resolve_access_mask<token>(desired_access);
    if (!success(status))
        return status;

    if (token_type != TOKEN_TYPE::Primary && token_type != TOKEN_TYPE::Impersonation)
        return nt_status::BAD_TOKEN_TYPE;

    auto obj = copy_token(*this);
    if (!obj)
        return nt_status::INSUFFICIENT_RESOURCES;

    auto& tk = static_cast<token&>(obj.get());

    tk.token_type = token_type;

    auto allowed = tk.get_maximum_access_mask() | access_mask;

    if (desired_access == 0)
        desired_access = access_mask;

    if (maximum_allowed)
        desired_access |= allowed;

    if (desired_access & ~allowed)
        return nt_status::ACCESS_DENIED;

    // FIXME - only grant TOKEN_ASSIGN_PRIMARY if have assign primary token privilege

    handle_t h;

    status = t.proc->add_handle(tk, desired_access, true, h);
    if (!success(status))
        return status;

    *new_token = h;

    return nt_status::SUCCESS;
}

extern "C"
void trace_NtOpenThreadToken(uintptr_t* args) {
    auto thread_handle = (HANDLE)args[0];
    auto desired_access = (ACCESS_MASK)args[1];
    auto open_as_self = (bool)args[2];

    start_deferred_print();

    print("NtOpenThreadToken: thread_handle = ");
    print_handle(thread_handle);
    print(", desired_access = ");
    print_access_mask(desired_access);
    print(", open_as_self = {}\n", open_as_self ? "true" : "false");

    end_deferred_print();
}

extern "C"
nt_status NtOpenThreadToken(HANDLE thread_handle, ACCESS_MASK desired_access,
                            bool open_as_self, HANDLE* token_handle) {
    auto& t = *get_current_thread();
    nt_status status;
    bool maximum_allowed = false;
    object_ref threadobj, tokenobj;

    // FIXME - open_as_self

    TRACE3("NtOpenThreadToken", thread_handle, desired_access, open_as_self);

    status = deref_handle_check(thread_handle, object_type::thread,
                                THREAD_QUERY_INFORMATION, threadobj);
    if (!success(status))
        return status;

    auto& thread = static_cast<::thread&>(threadobj.get());

    if (desired_access & MAXIMUM_ALLOWED) {
        maximum_allowed = true;
        desired_access &= ~MAXIMUM_ALLOWED;
    }

    status = resolve_access_mask<token>(desired_access);
    if (!success(status))
        return status;

    {
        lock_guard lock(thread.token_lock);

        if (!thread.impersonation_token)
            return nt_status::NO_TOKEN;

        auto& tk = static_cast<token&>(thread.impersonation_token.get());

        tk.acquire();
        tokenobj = tk;
    }

    auto& tk = static_cast<token&>(tokenobj.get());

    auto allowed = tk.get_maximum_access_mask();

    if (maximum_allowed)
        desired_access |= allowed;

    if (desired_access & ~allowed)
        return nt_status::ACCESS_DENIED;

    handle_t h;

    status = t.proc->add_handle(tk, desired_access, true, h);
    if (!success(status))
        return status;

    *token_handle = h;

    return nt_status::SUCCESS;
}
