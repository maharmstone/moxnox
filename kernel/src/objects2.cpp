module;

#include <mutex>
#include <sys/stat.h>

module objects;

import handle;
import visit;
import secctl;
import token;
import section;
import event;
import timer;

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

template<object_can_have_handle T>
ACCESS_MASK mode_to_access_mask(uint32_t mode, uid_t uid, gid_t gid) {
    bool is_owner = false, is_group = false;
    bool read, write, execute;
    ACCESS_MASK ret = READ_CONTROL | SYNCHRONIZE;
    auto token = get_thread_token();
    auto& tk = static_cast<::token&>(token.get());

    bool has_backup_privilege = check_privilege(tk, backup_privilege);
    bool has_restore_privilege = check_privilege(tk, restore_privilege);

    if (uid != UID_NOBODY) {
        auto sid = uid_to_sid(uid);

        is_owner = sid_equal(tk.user, sid);

        if (!is_owner) {
            for (size_t i = 0; i < tk.num_groups; i++) {
                if (sid_equal(tk.groups[i], sid)) {
                    is_owner = true;
                    break;
                }
            }
        }
    }

    if (gid != GID_NOBODY) {
        auto sid = gid_to_sid(gid);

        for (size_t i = 0; i < tk.num_groups; i++) {
            if (sid_equal(tk.groups[i], sid)) {
                is_group = true;
                break;
            }
        }
    }

    if (is_owner) {
        read = mode & S_IRUSR;
        write = mode & S_IWUSR;
        execute = mode & S_IXUSR;

        ret |= WRITE_DAC;
    } else if (is_group) {
        read = mode & S_IRGRP;
        write = mode & S_IWGRP;
        execute = mode & S_IXGRP;
    } else {
        read = mode & S_IROTH;
        write = mode & S_IWOTH;
        execute = mode & S_IXOTH;
    }

    if (read || has_backup_privilege)
        ret |= T::generic_read;

    if (write || has_restore_privilege)
        ret |= T::generic_write;

    if (execute)
        ret |= T::generic_execute;

    if (has_restore_privilege)
        ret |= WRITE_DAC | WRITE_OWNER;

    return ret;
}

template ACCESS_MASK mode_to_access_mask<section>(uint32_t, uid_t, gid_t);
template ACCESS_MASK mode_to_access_mask<event>(uint32_t, uid_t, gid_t);
template ACCESS_MASK mode_to_access_mask<timer>(uint32_t, uid_t, gid_t);
