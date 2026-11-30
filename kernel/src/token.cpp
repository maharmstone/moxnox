module;

export module token;

import objects;

export class token : public object {
public:
    token() : object(object_type::token) { }

    void release() {
        if (--refcount == 0)
            delete this;
    }
};
