module;

export module token;

import objects;
import object_ref;

export class token : public object {
public:
    token() : object(object_type::token) { }

    void release() {
        if (--refcount == 0)
            delete this;
    }
};

export object_ref create_init_token();
