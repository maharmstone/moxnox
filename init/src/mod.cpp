module;

#include <string>
#include <vector>
#include <map>
#include <mutex>

export module init;

import nt;
import unique_handle;
import servctl;

using namespace std;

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

export enum class service_type {
    daemon,
    mount,
};

export struct service {
    service_status status = service_status::stopped;
    bool enabled;
    service_type type;

    struct {
        string command;
        vector<LUID> privs;
        string service_stdin;
        string service_stdout;
        string service_stderr;
        unique_handle proc;
    } daemon;

    struct {
        string block_device;
        string directory;
        string filesystem;
    } mount;
};

export unique_handle config_file_handle, secrets_file_handle;
export map<uid_t, user> users;
export map<gid_t, group> groups;
export map<string, uid_t, less<>> user_lookup;
export map<string, gid_t, less<>> group_lookup;
export map<string, service, less<>> services;
export span<char16_t> environment;
export mutex config_lock;

// init.cpp
export extern "C++"
nt_status create_process(u16string_view exe, u16string_view cmdline,
                         const char16_t* environment, optional<HANDLE> orig_stdin,
                         optional<HANDLE> orig_stdout, optional<HANDLE> orig_stderr,
                         unique_handle& proc, unique_handle& thread,
                         const unique_handle& token);
export extern "C++" bool check_privilege(HANDLE token, const LUID& priv);
export extern "C++" bool is_valid_utf8(string_view s);
export extern "C++" bool flush_config();

// log.cpp
export unsigned int log_thread(void*);
export unique_handle log_started_event;

// sec.cpp
export unsigned int security_thread(void*);
export unique_handle security_thread_started_event;

// services.cpp
export void start_services(string_view console_device);
export unsigned int services_thread(void*);
export unique_handle services_thread_started_event;

// keyboard.cpp
export unsigned int keyboard_thread(void*);
