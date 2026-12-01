module;

#include <string>
#include <map>

export module init;

import unique_handle;

using namespace std;

export struct user {
    string name;
    string dir;
    string shell;
};

export map<uid_t, user> users;

// log.cpp
export unsigned int log_thread(void*);
export unique_handle log_started_event;

// sec.cpp
export unsigned int security_thread(void*);
export unique_handle security_thread_started_event;
