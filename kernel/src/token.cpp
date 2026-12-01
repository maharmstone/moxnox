module;

#include <stddef.h>
#include <memory>
#include <span>

export module token;

import nt;
import objects;
import object_ref;

using namespace std;

struct MAX_SID {
    uint8_t Revision;
    uint8_t SubAuthorityCount;
    SID_IDENTIFIER_AUTHORITY IdentifierAuthority;
    uint32_t SubAuthority[SID_MAX_SUB_AUTHORITIES];
};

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
};

export object_ref create_init_token();
