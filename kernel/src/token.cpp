module;

#include <stddef.h>
#include <memory>
#include <span>

export module token;

import nt;
import objects;
import object_ref;
import secctl;

using namespace std;

export constexpr LUID create_token_privilege = { 2, 0 };
export constexpr LUID backup_privilege = { 17, 0 };
export constexpr LUID restore_privilege = { 18, 0 };
export constexpr LUID debug_privilege = { 20, 0 };

export class token : public object {
public:
    token() : object(object_type::token) { }

    static constexpr ACCESS_MASK generic_read = READ_CONTROL | TOKEN_QUERY_SOURCE | TOKEN_QUERY | TOKEN_DUPLICATE;
    static constexpr ACCESS_MASK generic_write = READ_CONTROL | TOKEN_ADJUST_SESSIONID | TOKEN_ADJUST_DEFAULT | TOKEN_ADJUST_GROUPS | TOKEN_ADJUST_PRIVILEGES;
    static constexpr ACCESS_MASK generic_execute = READ_CONTROL | TOKEN_IMPERSONATE | TOKEN_ASSIGN_PRIMARY;
    static constexpr ACCESS_MASK generic_all = TOKEN_ALL_ACCESS;
    static constexpr ACCESS_MASK valid_access_mask = TOKEN_ALL_ACCESS;

    void release() {
        if (--refcount == 0)
            delete this;
    }

    nt_status query_info(TOKEN_INFORMATION_CLASS info_class, span<uint8_t> buffer,
                         uint32_t& retlen, ACCESS_MASK access_mask);
    ACCESS_MASK get_maximum_access_mask();
    nt_status duplicate(ACCESS_MASK desired_access, bool effective_only,
                        TOKEN_TYPE token_type, HANDLE* new_token,
                        ACCESS_MASK access_mask);

    TOKEN_TYPE token_type;
    size_t num_privs = 0;
    unique_ptr<LUID[]> privs;
    MAX_SID user;
    size_t num_groups = 0;
    unique_ptr<MAX_SID[]> groups;
    MAX_SID primary_group;
    MAX_SID owner;
};

static_assert(object_can_have_handle<token>);

export object_ref create_init_token();
export object_ref get_thread_token();
export bool sid_equal(SID& sid1, SID& sid2);
export bool check_privilege(const token& tk, const LUID& priv);

export bool sid_equal(MAX_SID& sid1, SID& sid2) {
    return sid_equal(*(SID*)&sid1, sid2);
}

export bool sid_equal(SID& sid1, MAX_SID& sid2) {
    return sid_equal(sid1, *(SID*)&sid2);
}

export bool sid_equal(MAX_SID& sid1, MAX_SID& sid2) {
    return sid_equal(*(SID*)&sid1, *(SID*)&sid2);
}
