module;

export module token;

import nt;
import objects;
import object_ref;

export class token : public object {
public:
    token() : object(object_type::token) { }

    void release() {
        if (--refcount == 0)
            delete this;
    }

    TOKEN_TYPE token_type;
};

export object_ref create_init_token();
