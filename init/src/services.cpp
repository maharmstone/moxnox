module;

#include <string_view>
#include <span>
#include <memory>
#include <optional>
#include <string.h>

module init;

import print;
import format;
import unicode;
import secctl;

using namespace std;

template <typename... Args>
static void service_error(type_identity_t<checker<type_identity_t<Args>...>> fmt,
                          Args&&... args) {
    char buf[4096];

    auto sp = span(buf, sizeof(buf));

    sp = format_to(sp, fmt.sv, forward_as_tuple(std::forward<Args>(args)...));

    auto sv = string_view(buf, (size_t)(sp.data() - buf));

    print(" ({})\e[9999C\e[9D[ \e[1;31mfailed\e[0m ]\n", sv);
}

static unique_handle create_service_token(const service& serv) {
    HANDLE h;
    LUID auth_id = { 0, 0 };
    LARGE_INTEGER exp_time;
    TOKEN_USER user;
    TOKEN_GROUPS groups;
    unique_ptr<uint8_t[]> privsbuf;
    TOKEN_PRIMARY_GROUP primary_group;
    TOKEN_SOURCE source;

    static constexpr auto ROOT_SID = uid_to_sid(0);
    static constexpr auto ROOT_GROUP_SID = gid_to_sid(0);

    // FIXME - allow running as different users?

    exp_time.QuadPart = 0;

    user.User.Sid = (SID*)&ROOT_SID;
    user.User.Attributes = 0;

    groups.GroupCount = 1;
    groups.Groups[0].Sid = (SID*)&ROOT_GROUP_SID;
    groups.Groups[0].Attributes = 0;

    privsbuf.reset(new uint8_t[offsetof(TOKEN_PRIVILEGES, Privileges) + (serv.privs.size() * sizeof(LUID_AND_ATTRIBUTES))]);
    if (!privsbuf) {
        service_error("new failed");
        return unique_handle{};
    }

    auto& privs = *(TOKEN_PRIVILEGES*)privsbuf.get();

    privs.PrivilegeCount = (uint32_t)serv.privs.size();

    for (size_t i = 0; i < serv.privs.size(); i++) {
        privs.Privileges[i].Luid = serv.privs[i];
        privs.Privileges[i].Attributes = 0;
    }

    primary_group.PrimaryGroup = (SID*)&ROOT_GROUP_SID;

    strcpy(source.SourceName, "Moxnox");
    source.SourceIdentifier = { 0, 0 };

    auto status = NtCreateToken(&h, TOKEN_ASSIGN_PRIMARY, nullptr,
                                TOKEN_TYPE::Primary, &auth_id, &exp_time, &user,
                                &groups, &privs, nullptr, &primary_group,
                                nullptr, &source);
    if (!success(status)) {
        service_error("NtCreateToken returned {}", status);
        return unique_handle{};
    }

    return unique_handle{h};
}

static void start_service(string_view name, service& serv) {
    nt_status status;
    unique_handle proc, thread;
    unique_ptr<char16_t[]> cmdlinebuf;
    u16string_view exe;

    print("Starting {}...", name);

    auto token = create_service_token(serv);
    if (!token)
        return;

    auto cmdlinelen = utf8_to_utf16_len(serv.command);

    cmdlinebuf.reset(new char16_t[cmdlinelen]);
    if (!cmdlinebuf) {
        service_error("new failed");
        return;
    }

    utf8_to_utf16(span(cmdlinebuf.get(), cmdlinelen), serv.command);

    auto cmdline = u16string_view(cmdlinebuf.get(), cmdlinelen);

    // FIXME - what if program path contains spaces?
    if (auto sp = cmdline.find(u' '); sp != u16string_view::npos)
        exe = u16string_view(cmdline.data(), sp);
    else
        exe = cmdline;

    // FIXME - put std HANDLEs to /dev/null?

    status = create_process(exe, cmdline, environment.data(), nullopt, nullopt,
                            nullopt, proc, thread, token);
    if (!success(status)) {
        service_error("create_process returned {}", status);
        return;
    }

    print("\e[9999C\e[8D[ \e[32mokay\e[0m ]\n");

    swap(serv.proc, proc);
}

void start_services() {
    bool first = true;

    for (auto& [name, serv] : services) {
        if (serv.enabled) {
            if (first) {
                print("\n");
                first = false;
            }

            start_service(name, serv);
        }
    }

    if (!first)
        print("\n");
}
