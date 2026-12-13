module;

#include <string>
#include <vector>
#include <map>
#include <nlohmann/json.hpp>

export module init;

import nt;
import unique_handle;

using namespace std;
using nlohmann::json;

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

export unique_handle config_file_handle, secrets_file_handle;
export map<uid_t, user> users;
export map<gid_t, group> groups;
export map<string, uid_t, less<>> user_lookup;
export map<string, gid_t, less<>> group_lookup;
export json config_json, secrets_json;

// log.cpp
export unsigned int log_thread(void*);
export unique_handle log_started_event;

// sec.cpp
export unsigned int security_thread(void*);
export unique_handle security_thread_started_event;
