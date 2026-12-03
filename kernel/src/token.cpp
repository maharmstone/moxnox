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

export class token : public object {
public:
    token() : object(object_type::token) { }

    void release() {
        if (--refcount == 0)
            delete this;
    }

    nt_status query_info(TOKEN_INFORMATION_CLASS info_class, span<uint8_t> buffer,
                         uint32_t& retlen, ACCESS_MASK access_mask);

    TOKEN_TYPE token_type;
    size_t num_privs = 0;
    unique_ptr<LUID[]> privs;
    MAX_SID user;
    size_t num_groups = 0;
    unique_ptr<MAX_SID[]> groups;
    MAX_SID primary_group;
    MAX_SID owner;
};

export object_ref create_init_token();
export object_ref get_thread_token();
