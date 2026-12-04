// SPDX-License-Identifier: GPL-2.0-only
module;

#include <atomic>

export module event;

import nt;
import object_ref;
import objects;

using namespace std;

export class event : public sync_object {
public:
    event(bool autoreset) : sync_object(object_type::event, false), autoreset(autoreset) { }

    void release() {
        if (--refcount == 0)
            delete this;
    }

    static constexpr ACCESS_MASK generic_read = READ_CONTROL | EVENT_QUERY_STATE;
    static constexpr ACCESS_MASK generic_write = READ_CONTROL | EVENT_MODIFY_STATE;
    static constexpr ACCESS_MASK generic_execute = READ_CONTROL | SYNCHRONIZE;
    static constexpr ACCESS_MASK generic_all = EVENT_ALL_ACCESS;
    static constexpr ACCESS_MASK valid_access_mask = EVENT_ALL_ACCESS;

    static constexpr ACCESS_MASK get_maximum_access_mask() {
        return valid_access_mask;
    }

    void on_wake();
    void set_holding_sync_lock();

    bool autoreset;
};

static_assert(is_sync_object<event>);
static_assert(object_has_on_wake<event>);
static_assert(object_can_have_handle<event>);

export object_ref create_event(bool autoreset);
export void set_event(event& e);
export void reset_event(event& e);
