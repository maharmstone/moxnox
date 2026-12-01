module;

#include <stddef.h>
#include <memory>

export module token;

import nt;
import objects;
import object_ref;

using namespace std;

export class token : public object {
public:
    token() : object(object_type::token) { }

    void release() {
        if (--refcount == 0)
            delete this;
    }

    TOKEN_TYPE token_type;
    size_t num_privs = 0;
    unique_ptr<LUID[]> privs;
};

export object_ref create_init_token();
