module;

#include <string>
#include <vector>
#include <map>

export module init;

import nt;
import unique_handle;

using namespace std;

export const LUID create_token_privilege{2, 0};
export const LUID tcb_privilege{7, 0};
export const LUID backup_privilege{17, 0};
export const LUID restore_privilege{18, 0};
export const LUID debug_privilege{20, 0};

export const LUID logon_privilege{1, 0x4d784e78};

export struct user {
    string name;
    string dir;
    string shell;
    gid_t gid;
    vector<gid_t> groups;
    string password;
    vector<LUID> privs;
};

export struct group {
    string name;
    vector<uid_t> members;
    vector<LUID> privs;
};

export map<uid_t, user> users;
export map<gid_t, group> groups;
export map<string, uid_t, less<>> user_lookup;
export map<string, gid_t, less<>> group_lookup;

// log.cpp
export unsigned int log_thread(void*);
export unique_handle log_started_event;

// sec.cpp
export unsigned int security_thread(void*);
export unique_handle security_thread_started_event;
