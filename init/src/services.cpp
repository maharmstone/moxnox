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

static bool open_service_handle(string_view name, bool for_reading,
                                unique_handle& uh) {
    HANDLE h;
    nt_status status;
    IO_STATUS_BLOCK iosb;
    OBJECT_ATTRIBUTES oa;
    UNICODE_STRING us;
    ACCESS_MASK access;
    unique_ptr<char16_t[]> buf;

    auto len = utf8_to_utf16_len(name);

    buf.reset(new char16_t[len]);
    if (!buf) {
        service_error("new failed");
        return false;
    }

    utf8_to_utf16(span(buf.get(), len), name);

    us.Buffer = buf.get();
    us.Length = us.MaximumLength = (uint16_t)(len * sizeof(char16_t));

    memset(&oa, 0, sizeof(oa));
    oa.Length = sizeof(oa);
    oa.ObjectName = &us;

    if (for_reading)
        access = FILE_READ_DATA | SYNCHRONIZE;
    else
        access = FILE_WRITE_DATA | SYNCHRONIZE;

    status = NtOpenFile(&h, access, &oa, &iosb,
                        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                        FILE_NON_DIRECTORY_FILE);
    if (!success(status)) {
        service_error("NtOpenFile returned {}", status);
        return false;
    }

    uh.reset(h);

    return true;
}

static void start_service(string_view name, service& serv) {
    nt_status status;
    unique_handle proc, thread;
    unique_ptr<char16_t[]> cmdlinebuf;
    u16string_view exe;
    unique_handle uhstdin, uhstdout, uhstderr;
    optional<HANDLE> hstdin, hstdout, hstderr;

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

    if (!serv.service_stdin.empty()) {
        if (!open_service_handle(serv.service_stdin, true, uhstdin))
            return;

        hstdin = uhstdin.get();
    }

    if (!serv.service_stdout.empty()) {
        if (!open_service_handle(serv.service_stdout, false, uhstdout))
            return;

        hstdout = uhstdout.get();
    }

    if (!serv.service_stderr.empty()) {
        if (!open_service_handle(serv.service_stderr, false, uhstderr))
            return;

        hstderr = uhstderr.get();
    }

    status = create_process(exe, cmdline, environment.data(), hstdin, hstdout,
                            hstderr, proc, thread, token);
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
