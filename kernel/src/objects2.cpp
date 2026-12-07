module;

#include <mutex>

module objects;

import handle;
import visit;

using namespace std;

name_entry::~name_entry() {
    {
        lock_guard lock(name_lock);

        if (!obj)
            return;

        remove_entry_list(le);
    }

    object_release(*obj);
}
