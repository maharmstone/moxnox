// SPDX-License-Identifier: GPL-2.0-only
#include <sys/stat.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <pwd.h>
#include <span>
#include <string_view>
#include <utility>
#include <algorithm>
#include <mutex>
#include <optional>
#include <nlohmann/json.hpp>

using namespace std;
using nlohmann::json;

import nt;
import ntdll;
import pe;
import print;
import unique_handle;
import moxnox_ioctls;
import evdev;
import unicode;
import pagesize;
import init;
import secctl;
import timepage;

#undef errno
import errno;

static unique_handle token;

json config_json, secrets_json;

static const string_view default_config = R"({
    "groups": [
        {
            "gid": 0,
            "name": "root",
            "members": ["root"]
        },
        {
            "gid": 1000,
            "name": "users",
            "members": [],
            "privileges": [
                "shutdown"
            ]
        },
        {
            "gid": 1001,
            "name": "wheel",
            "members": [],
            "privileges": [
                "logon"
            ]
        },
        {
            "gid": 4294967294,
            "name": "nobody",
            "members": ["nobody"]
        }
    ],
    "users": [
        {
            "dir": "/root",
            "group": "root",
            "name": "root",
            "shell": "/bin/bash.exe",
            "uid": 0,
            "privileges": [
                "backup",
                "restore",
                "debug",
                "logon",
                "tcb",
                "shutdown",
                "system_time",
                "trace",
                "mount",
                "create_global"
            ]
        },
        {
            "dir": "/",
            "group": "nobody",
            "name": "nobody",
            "shell": "/bin/false.exe",
            "uid": 4294967294
        }
    ],
    "services": {
        "sshd": {
            "command": "/bin/sshd.exe -D",
            "enabled": true,
            "privileges": [
                "backup",
                "tcb",
                "logon"
            ],
            "stdin": "/dev/null",
            "stdout": "/dev/null",
            "stderr": "/dev/null",
            "type": "daemon"
        }
    }
}
)";

static constexpr uint32_t bytes_to_pages(size_t bytes) {
    return (uint32_t)((bytes + PAGE_SIZE - 1) / PAGE_SIZE);
}

static size_t calc_environment_size(const char16_t* env) {
    size_t ret = 0;

    while (*env) {
        auto sv = u16string_view(env);

        ret += sv.size() * sizeof(char16_t);
        ret += sizeof(char16_t);

        env += sv.size() + 1;
    }

    ret += sizeof(char16_t);

    return ret;
}

nt_status create_process(u16string_view exe, u16string_view cmdline,
                         const char16_t* environment, optional<HANDLE> orig_stdin,
                         optional<HANDLE> orig_stdout, optional<HANDLE> orig_stderr,
                         unique_handle& proc, unique_handle& thread,
                         const unique_handle& token) {
    HANDLE h, stdinh = 0, stdouth, stderrh, curdirh = 0;
    unique_handle file, sect;
    OBJECT_ATTRIBUTES oa;
    UNICODE_STRING us;
    IO_STATUS_BLOCK iosb;
    SECTION_IMAGE_INFORMATION sii;
    PROCESS_BASIC_INFORMATION pbi;
    RTL_USER_PROCESS_PARAMETERS params;
    PEB newpeb;
    INITIAL_TEB initial_teb;
    CONTEXT context;
    CLIENT_ID client_id;
    nt_status status;
    auto teb = NtCurrentTeb();
    auto peb = teb->ProcessEnvironmentBlock;

    // open file

    memset(&oa, 0, sizeof(oa));
    oa.Length = sizeof(OBJECT_ATTRIBUTES);
    oa.ObjectName = &us;
    oa.RootDirectory = peb->ProcessParameters->CurrentDirectory.Handle;

    us.Length = us.MaximumLength = (uint16_t)(exe.size() * sizeof(char16_t));
    us.Buffer = (char16_t*)exe.data();

    status = NtOpenFile(&h, FILE_READ_DATA, &oa, &iosb,
                        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                        FILE_NON_DIRECTORY_FILE);
    if (!success(status))
        return status;

    file.reset(h);

    // create section

    status = NtCreateSection(&h, SECTION_QUERY | SECTION_MAP_EXECUTE, nullptr,
                             nullptr, PAGE_READONLY, SEC_IMAGE, file.get());
    if (!success(status))
        return status;

    sect.reset(h);

    status = NtQuerySection(sect.get(), SECTION_INFORMATION_CLASS::ImageInformation,
                            &sii, sizeof(SECTION_IMAGE_INFORMATION), nullptr);
    if (!success(status))
        return status;

    // create process

    status = NtCreateProcess(&h, PROCESS_CREATE_THREAD | PROCESS_VM_OPERATION |
                             PROCESS_VM_READ | PROCESS_VM_WRITE | PROCESS_DUP_HANDLE |
                             PROCESS_QUERY_LIMITED_INFORMATION | PROCESS_TERMINATE |
                             SYNCHRONIZE, nullptr, NtCurrentProcess(), false, sect.get(),
                             0, token.get());
    if (!success(status))
        return status;

    proc.reset(h);

    // duplicate handles

    if (!orig_stdin.has_value())
        orig_stdin = peb->ProcessParameters->StandardInput;

    if (!orig_stdout.has_value())
        orig_stdout = peb->ProcessParameters->StandardOutput;

    if (!orig_stderr.has_value())
        orig_stderr = peb->ProcessParameters->StandardError;

    status = NtDuplicateObject(NtCurrentProcess(), *orig_stdin,
                               proc.get(), &stdinh, 0, 0,
                               DUPLICATE_SAME_ATTRIBUTES | DUPLICATE_SAME_ACCESS);
    if (!success(status))
        return status;

    status = NtDuplicateObject(NtCurrentProcess(), *orig_stdout,
                               proc.get(), &stdouth, 0, 0,
                               DUPLICATE_SAME_ATTRIBUTES | DUPLICATE_SAME_ACCESS);
    if (!success(status))
        return status;

    status = NtDuplicateObject(NtCurrentProcess(), *orig_stderr,
                               proc.get(), &stderrh, 0, 0,
                               DUPLICATE_SAME_ATTRIBUTES | DUPLICATE_SAME_ACCESS);
    if (!success(status))
        return status;

    status = NtDuplicateObject(NtCurrentProcess(), peb->ProcessParameters->CurrentDirectory.Handle,
                               proc.get(), &curdirh, 0, 0,
                               DUPLICATE_SAME_ATTRIBUTES | DUPLICATE_SAME_ACCESS);
    if (!success(status))
        return status;

    // take copy of PEB

    status = NtQueryInformationProcess(proc.get(), PROCESS_INFORMATION_CLASS::BasicInformation,
                                       &pbi, sizeof(pbi), nullptr);
    if (!success(status))
        return status;

    status = NtReadVirtualMemory(proc.get(), pbi.PebBaseAddress, &newpeb,
                                 sizeof(PEB), nullptr);
    if (!success(status))
        return status;

    // take copy of ProcessParameters

    status = NtReadVirtualMemory(proc.get(), newpeb.ProcessParameters, &params,
                                 sizeof(params), nullptr);
    if (!success(status))
        return status;

    // change handles and set params

    params.StandardInput = stdinh;
    params.StandardOutput = stdouth;
    params.StandardError = stderrh;
    params.CurrentDirectory.Handle = curdirh;
    params.StartingX = 0;
    params.StartingY = 0;
    params.CountX = 0;
    params.CountY = 0;
    params.CountCharsX = 0;
    params.CountCharsY = 0;
    params.FillAttribute = 0;
    params.WindowFlags = 0;
    params.ShowWindowFlags = 0;

    {
        mn_peb_lock lock;
        lock_guard lg(lock);

        // copy current directory string

        params.CurrentDirectory.DosPath.Length = min(params.CurrentDirectory.DosPath.MaximumLength,
                                                     peb->ProcessParameters->CurrentDirectory.DosPath.Length);

        status = NtWriteVirtualMemory(proc.get(), params.CurrentDirectory.DosPath.Buffer,
                                      peb->ProcessParameters->CurrentDirectory.DosPath.Buffer,
                                      params.CurrentDirectory.DosPath.Length, nullptr);
        if (!success(status))
            return status;
    }

    // allocate misc block

    size_t misc_block_size = (cmdline.size() + 1) * sizeof(char16_t);
    unique_ptr<uint8_t[]> misc_block;
    void* proc_misc_block = nullptr;

    {
        mn_peb_lock lock;
        lock_guard lg(lock);

        size_t environment_size;

        if (environment)
            environment_size = calc_environment_size(environment);
        else
            environment_size = peb->ProcessParameters->EnvironmentSize;

        misc_block_size += environment_size;

        misc_block.reset(new uint8_t[misc_block_size]);
        if (!misc_block) {
            print_stderr("new failed\n");
            return nt_status::INSUFFICIENT_RESOURCES;
        }

        // allocate misc block in process

        size_t proc_misc_block_size = bytes_to_pages(misc_block_size) << PAGE_SHIFT;

        status = NtAllocateVirtualMemory(proc.get(), &proc_misc_block, 0,
                                         &proc_misc_block_size,
                                         MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
        if (!success(status))
            return status;

        // copy cmdline

        auto ptr = misc_block.get();

        memcpy(misc_block.get(), cmdline.data(), cmdline.size() * sizeof(char16_t));
        ptr += cmdline.size() * sizeof(char16_t);

        *ptr = 0;
        ptr++;

        params.CommandLine.Length = (uint16_t)(cmdline.size() * sizeof(char16_t));
        params.CommandLine.MaximumLength = (uint16_t)((cmdline.size() + 1) * sizeof(char16_t));
        params.CommandLine.Buffer = (char16_t*)proc_misc_block;

        if (environment)
            memcpy(ptr, environment, environment_size);
        else {
            memcpy(ptr, peb->ProcessParameters->Environment,
                   peb->ProcessParameters->EnvironmentSize);
        }

        params.Environment = (uint8_t*)proc_misc_block + (ptr - misc_block.get());
        params.EnvironmentSize = environment_size;
    }

    // copy misc block

    status = NtWriteVirtualMemory(proc.get(), proc_misc_block, misc_block.get(),
                                  (uint32_t)misc_block_size, nullptr);
    if (!success(status))
        return status;

    // write ProcessParameters back

    status = NtWriteVirtualMemory(proc.get(), newpeb.ProcessParameters, &params,
                                  sizeof(params), nullptr);
    if (!success(status))
        return status;

    // create thread

    memset(&initial_teb, 0, sizeof(initial_teb));

    void* stack = nullptr;
    auto stack_size = max((size_t)0x100000, sii.MaximumStackSize);

    status = NtAllocateVirtualMemory(proc.get(), &stack, 0, &stack_size,
                                     MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    if (!success(status))
        return status;

    initial_teb.OldStackBase = nullptr;
    initial_teb.OldStackLimit = nullptr;
    initial_teb.StackBase = (uint8_t*)stack + stack_size;
    initial_teb.StackLimit = (uint8_t*)stack + stack_size;
    initial_teb.StackAllocationBase = stack;

    memset(&context, 0, sizeof(context));
#ifdef __aarch64__
    context.Pc = (uintptr_t)sii.TransferAddress;
    context.Sp = (uintptr_t)initial_teb.StackBase - 0x10;
#elifdef __x86_64__
    context.Rip = (uintptr_t)sii.TransferAddress;
    context.Rsp = (uintptr_t)initial_teb.StackBase - 0x28; // 0x20 bytes for MS ABI, 0x8 for return pointer
    context.EFlags = 0x200;
#endif
    context.ContextFlags = CONTEXT_CONTROL | CONTEXT_INTEGER | CONTEXT_SEGMENTS;

    status = NtCreateThread(&h, THREAD_RESUME, nullptr, proc.get(),
                            &client_id, &context, &initial_teb, true);
    if (!success(status))
        return status;

    thread.reset(h);

    status = NtResumeThread(thread.get(), nullptr);
    if (!success(status))
        return status;

    return nt_status::SUCCESS;
}

static void prepare_environment() {
    struct passwd pwd, *pwdres;
    char pwdbuf[1024];

    // FIXME - better way of doing this
    static const u16string_view vars[] = {
        u"PATH=/bin",
        u"LD_LIBRARY_PATH=/lib:.",
        u"CONFIG_SITE=/share/config.site",
        u"TZ=GB" // FIXME - should be set by user
    };

    // FIXME - USER environment variable

    static const u16string_view home_prefix = u"HOME=";
    static const u16string_view shell_prefix = u"SHELL=";

    if (getpwuid_r(0, &pwd, pwdbuf, sizeof(pwdbuf), &pwdres) != 0 || !pwdres) {
        print_stderr("getpwuid_r failed for root\n");
        NtTerminateProcess(NtCurrentProcess(), nt_status::INTERNAL_ERROR);
        unreachable();
    }

    auto u16homelen = utf8_to_utf16_len(pwdres->pw_dir);
    auto u16shelllen = utf8_to_utf16_len(pwdres->pw_shell);

    size_t len = 1;

    for (auto v : vars) {
        len += v.size() + 1;
    }

    len += home_prefix.size() + u16homelen + 1;
    len += shell_prefix.size() + u16shelllen + 1;

    auto env = (char16_t*)malloc(len * sizeof(char16_t));
    if (!env) {
        NtTerminateThread(NtCurrentThread(), nt_status::INSUFFICIENT_RESOURCES);
        unreachable();
    }

    auto ptr = env;

    for (auto v : vars) {
        memcpy(ptr, v.data(), v.size() * sizeof(char16_t));
        ptr += v.size();
        *ptr = 0;
        ptr++;
    }

    memcpy(ptr, home_prefix.data(), home_prefix.size() * sizeof(char16_t));
    ptr += home_prefix.size();
    utf8_to_utf16(span(ptr, u16homelen), pwdres->pw_dir);
    ptr += u16homelen;
    *ptr = 0;
    ptr++;

    memcpy(ptr, shell_prefix.data(), shell_prefix.size() * sizeof(char16_t));
    ptr += shell_prefix.size();
    utf8_to_utf16(span(ptr, u16shelllen), pwdres->pw_shell);
    ptr += u16shelllen;
    *ptr = 0;
    ptr++;

    *ptr = 0;

    environment = span(env, len);
}

static void mount_dev() {
    OBJECT_ATTRIBUTES oa;
    UNICODE_STRING us;
    IO_STATUS_BLOCK iosb;
    unique_handle vfsctl, dir;
    nt_status status;

    static const u16string_view directory = u"/dev";
    static const string_view mount_type = "devfs";

    auto e = getenv("VFSCTL");

    if (!e || !e[0]) {
        print("Could not read VFSCTL environment variable.\n");
        NtTerminateThread(NtCurrentThread(), nt_status::INTERNAL_ERROR);
        unreachable();
    }

    uintptr_t h = 0;

    auto e2 = string_view(e);
    while (!e2.empty()) {
        if (e2.front() < '0' || e2.front() > '9') {
            print("Could not parse VFSCTL value \"{}\" as integer.\n", e);
            NtTerminateThread(NtCurrentThread(), nt_status::INTERNAL_ERROR);
            unreachable();
        }

        h *= 10;
        h += (uintptr_t)(e2.front() - '0');
        e2 = string_view(e2.data() + 1, e2.size() - 1);
    }

    vfsctl.reset(h);

    // open or create directory

    memset(&oa, 0, sizeof(oa));
    oa.Length = sizeof(OBJECT_ATTRIBUTES);
    oa.ObjectName = &us;

    us.Length = us.MaximumLength = (uint16_t)(directory.size() * sizeof(char16_t));
    us.Buffer = (char16_t*)directory.data();

    status = NtCreateFile(&h, 0, &oa, &iosb, nullptr, 0, 0,
                          FILE_OPEN_IF, FILE_DIRECTORY_FILE, nullptr, 0);
    if (success(status))
        dir.reset(h);
    else {
        print("NtCreateFile returned {} for {}\n", status, directory);
        NtTerminateThread(NtCurrentThread(), status);
        unreachable();
    }

    size_t buflen = sizeof(MOXNOX_VFSCTL_MOUNT) + mount_type.size();
    auto buf = (MOXNOX_VFSCTL_MOUNT*)malloc(buflen);
    if (!buf) {
        print("malloc failed\n");
        NtTerminateThread(NtCurrentThread(), nt_status::INSUFFICIENT_RESOURCES);
        unreachable();
    }

    buf->mount_type = sizeof(MOXNOX_VFSCTL_MOUNT);
    buf->source = 0;
    buf->directory = dir.get();
    buf->options = 0;
    memcpy((char*)buf + buf->mount_type, mount_type.data(), mount_type.size());

    status = NtDeviceIoControlFile(vfsctl.get(), 0, nullptr, nullptr, &iosb,
                                   IOCTL_MOXNOX_VFSCTL_MOUNT, buf,
                                   (uint32_t)buflen, nullptr, 0);
    if (!success(status)) {
        print("IOCTL_MOXNOX_VFSCTL_MOUNT returned {}\n", status);
        NtTerminateThread(NtCurrentThread(), status);
        unreachable();
    }

    free(buf);
}

static unsigned int power_button_thread(void*) {
    auto peb = NtCurrentTeb()->ProcessEnvironmentBlock;
    OBJECT_ATTRIBUTES oa;
    UNICODE_STRING us;
    IO_STATUS_BLOCK iosb;
    NTSTATUS status;
    HANDLE h;

    static const u16string_view fn = u"/dev/keyboard";

    us.Length = us.MaximumLength = (uint16_t)(fn.size() * sizeof(char16_t));
    us.Buffer = (char16_t*)fn.data();

    memset(&oa, 0, sizeof(oa));
    oa.Length = sizeof(OBJECT_ATTRIBUTES);
    oa.ObjectName = &us;
    oa.RootDirectory = peb->ProcessParameters->CurrentDirectory.Handle;

    status = NtCreateFile(&h, FILE_READ_DATA, &oa, &iosb, nullptr, FILE_ATTRIBUTE_NORMAL,
                          FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                          FILE_OPEN, 0, nullptr, 0);
    if (!success(status)) {
        print_stderr("NtCreateFile returned {}\n", status);
        return 1;
    }

    unique_handle power_button{h};

    while (true) {
        input_event_with_id ev;

        status = NtReadFile(power_button.get(), 0, nullptr, nullptr,
                            &iosb, &ev, sizeof(ev), nullptr, nullptr);

        if (status == nt_status::ALERTED)
            continue;
        else if (!success(status)) {
            print_stderr("NtReadFile returned {}\n", status);
            return 1;
        }

        if (ev.ev.type != evdev_type::EV_KEY)
            continue;

        auto code = (evdev_key_code)ev.ev.code;

        if (code == evdev_key_code::KEY_POWER && ev.ev.value == 1) {
            status = NtShutdownSystem(SHUTDOWN_ACTION::ShutdownPowerOff);

            // shouldn't return

            print_stderr("NtShutdownSystem returned {}\n", status);
        }
    }

    return 0;
}

static void thread_start(uint32_t (*func)(void*), void* param) {
    auto ret = func(param);

    RtlExitUserThread((nt_status)ret);
}

static nt_status create_thread(uint32_t (*start)(void*), void* param,
                               unique_handle& handle) {
    nt_status status;
    HANDLE h;
    CLIENT_ID client_id;
    CONTEXT context;
    INITIAL_TEB initial_teb;
    void* stack = nullptr;
    size_t stack_size;

    memset(&initial_teb, 0, sizeof(initial_teb));

    {
        auto& peb = *NtCurrentTeb()->ProcessEnvironmentBlock;
        auto& dos_header = *(IMAGE_DOS_HEADER*)peb.ImageBaseAddress;
        auto& nt_header = *(IMAGE_NT_HEADERS*)((uint8_t*)&dos_header + dos_header.e_lfanew);

        stack_size = 0x100000;

        if (nt_header.OptionalHeader32.Magic == IMAGE_NT_OPTIONAL_HDR64_MAGIC)
            stack_size = max(stack_size, (size_t)nt_header.OptionalHeader64.SizeOfStackReserve);
        else
            stack_size = max(stack_size, (size_t)nt_header.OptionalHeader32.SizeOfStackReserve);
    }

    status = NtAllocateVirtualMemory(NtCurrentProcess(), &stack, 0, &stack_size,
                                     MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    if (!success(status)) {
        print_stderr("NtAllocateVirtualMemory returned {}\n", status);
        return status;
    }

    initial_teb.OldStackBase = nullptr;
    initial_teb.OldStackLimit = nullptr;
    initial_teb.StackBase = (uint8_t*)stack + stack_size;
    initial_teb.StackLimit = (uint8_t*)stack + stack_size;
    initial_teb.StackAllocationBase = stack;

    memset(&context, 0, sizeof(context));
#ifdef __aarch64__
    context.Pc = (uintptr_t)thread_start;
    context.Sp = (uintptr_t)initial_teb.StackBase - 0x10;
    context.X0 = (uintptr_t)start;
    context.X1 = (uintptr_t)param;
#elifdef __x86_64__
    context.Rip = (uintptr_t)thread_start;
    context.Rsp = (uintptr_t)initial_teb.StackBase - 0x28; // 0x20 bytes for MS ABI, 0x8 for return pointer
    context.EFlags = 0x200;
    context.Rcx = (uintptr_t)start;
    context.Rdx = (uintptr_t)param;
#endif
    context.ContextFlags = CONTEXT_CONTROL | CONTEXT_INTEGER | CONTEXT_SEGMENTS;

    status = NtCreateThread(&h, THREAD_RESUME, nullptr, NtCurrentProcess(),
                            &client_id, &context, &initial_teb, true);

    if (!success(status)) {
        print_stderr("NtCreateThread returned {}\n", status);
        return status;
    }

    handle.reset(h);

    status = NtResumeThread(h, nullptr);
    if (!success(status)) {
        print_stderr("NtResumeThread returned {}\n", status);
        return status;
    }

    return nt_status::SUCCESS;
}

static unique_handle create_token() {
    HANDLE h;
    LUID auth_id = { 0, 0 };
    LARGE_INTEGER exp_time;
    TOKEN_USER user;
    TOKEN_GROUPS groups;
    uint32_t num_privs = 1;
    unique_ptr<uint8_t[]> privsbuf;
    TOKEN_PRIMARY_GROUP primary_group;
    TOKEN_SOURCE source;

    static constexpr auto ROOT_SID = uid_to_sid(0);
    static constexpr auto ROOT_GROUP_SID = gid_to_sid(0);

    exp_time.QuadPart = 0;

    user.User.Sid = (SID*)&ROOT_SID;
    user.User.Attributes = 0;

    groups.GroupCount = 1;
    groups.Groups[0].Sid = (SID*)&ROOT_GROUP_SID;
    groups.Groups[0].Attributes = 0;

    privsbuf.reset(new uint8_t[offsetof(TOKEN_PRIVILEGES, Privileges) + (num_privs * sizeof(LUID_AND_ATTRIBUTES))]);
    if (!privsbuf) {
        print_stderr("new failed\n");
        return unique_handle{};
    }

    auto& privs = *(TOKEN_PRIVILEGES*)privsbuf.get();

    privs.PrivilegeCount = num_privs;
    privs.Privileges[0].Luid = logon_privilege;
    privs.Privileges[0].Attributes = 0;

    primary_group.PrimaryGroup = (SID*)&ROOT_GROUP_SID;

    strcpy(source.SourceName, "Moxnox");
    source.SourceIdentifier = { 0, 0 };

    auto status = NtCreateToken(&h, TOKEN_ASSIGN_PRIMARY, nullptr,
                                TOKEN_TYPE::Primary, &auth_id, &exp_time, &user,
                                &groups, &privs, nullptr, &primary_group,
                                nullptr, &source);
    if (!success(status)) {
        print_stderr("NtCreateToken returned {}\n", status);
        return unique_handle{};
    }

    return unique_handle{h};
}

static bool load_groups(const json& j, map<gid_t, vector<string>>& group_members) {
    auto gj = j.find("groups");

    if (gj == j.end())
        return true;

    if (gj->type() != json::value_t::array) {
        print_stderr("config data $.groups was not an array\n");
        return false;
    }

    for (const auto& g : *gj) {
        string name;
        gid_t gid;
        vector<string> members;
        vector<LUID> privs;

        if (g.type() != json::value_t::object) {
            print_stderr("config data $.groups[] was not an object\n");
            return false;
        }

        if (g.contains("name")) {
            auto& v = g.at("name");

            if (v.type() != json::value_t::string) {
                print_stderr("config data $.groups[].name was not a string\n");
                return false;
            }

            name = (string)v;

            if (name.empty()) {
                print_stderr("config data $.groups[].name was an empty string\n");
                return false;
            }

            if (name.find('\0') != string::npos) {
                print_stderr("config data $.groups[].name contains NUL\n");
                return false;
            }
        } else {
            print_stderr("config data $.groups[].name missing\n");
            return false;
        }

        if (g.contains("gid")) {
            auto& v = g.at("gid");

            if (v.type() != json::value_t::number_unsigned) {
                print_stderr("config data $.groups[].gid was not an unsigned integer\n");
                return false;
            }

            gid = (gid_t)v;

            if (gid == 4294967295) { // so getgrent doesn't wrap
                print_stderr("config data $.groups[].gid has invalid value\n");
                return false;
            }
        } else {
            print_stderr("config data $.groups[].gid missing\n");
            return false;
        }

        if (g.contains("members")) {
            auto& v = g.at("members");

            if (v.type() != json::value_t::array) {
                print_stderr("config data $.groups[].members was not an array\n");
                return false;
            }

            for (const auto& s : v) {
                if (s.type() != json::value_t::string) {
                    print_stderr("config data $.groups[].members[] was not a string\n");
                    return false;
                }

                members.emplace_back((string)s);
            }
        }

        if (g.contains("privileges")) {
            auto& v = g.at("privileges");

            if (v.type() != json::value_t::array) {
                print_stderr("config data $.groups[].privileges was not an array\n");
                return false;
            }

            for (const auto& p : v) {
                if (p.type() != json::value_t::string) {
                    print_stderr("config data $.groups[].privileges[] was not a string\n");
                    return false;
                }

                auto priv = lookup_privilege((string)p);
                if (!priv) {
                    print_stderr("config data $.groups[].privileges[] had unknown value \"{}\"\n", string_view((string)p));
                    return false;
                }

                for (size_t i = 0; i < privs.size(); i++) {
                    if (privs[i].LowPart == priv->LowPart && privs[i].HighPart == priv->HighPart) {
                        print_stderr("config data $.groups[].privileges[] had duplicate value\n");
                        return false;
                    }
                }

                privs.emplace_back(*priv);
            }
        }

        auto s = group{
            .name = name,
            .members = {},
            .privs = privs,
        };

        if (groups.contains(gid)) {
            print_stderr("config data $.groups contains multiple entries with gid {}\n", gid);
            return false;
        }

        if (group_lookup.contains(name)) {
            print_stderr("config data $.groups contains multiple entries called {}\n", string_view(name));
            return false;
        }

        groups.emplace(gid, s);
        group_lookup.emplace(name, gid);

        group_members.emplace(gid, move(members));
    }

    return true;
}

static bool load_users(const json& j) {
    auto uj = j.find("users");

    if (uj == j.end())
        return true;

    if (uj->type() != json::value_t::array) {
        print_stderr("config data $.users was not an array\n");
        return false;
    }

    for (const auto& u : *uj) {
        string dir, name, shell;
        uid_t uid;
        gid_t gid;
        vector<LUID> privs;

        if (u.type() != json::value_t::object) {
            print_stderr("config data $.users[] was not an object\n");
            return false;
        }

        if (u.contains("dir")) {
            auto& v = u.at("dir");

            if (v.type() != json::value_t::string) {
                print_stderr("config data $.users[].dir was not a string\n");
                return false;
            }

            dir = (string)v;
        }

        if (u.contains("name")) {
            auto& v = u.at("name");

            if (v.type() != json::value_t::string) {
                print_stderr("config data $.users[].name was not a string\n");
                return false;
            }

            name = (string)v;

            if (name.empty()) {
                print_stderr("config data $.users[].name was an empty string\n");
                return false;
            }
        } else {
            print_stderr("config data $.users[].name missing\n");
            return false;
        }

        if (u.contains("shell")) {
            auto& v = u.at("shell");

            if (v.type() != json::value_t::string) {
                print_stderr("config data $.users[].shell was not a string\n");
                return false;
            }

            shell = (string)v;
        }

        if (u.contains("uid")) {
            auto& v = u.at("uid");

            if (v.type() != json::value_t::number_unsigned) {
                print_stderr("config data $.users[].uid was not an unsigned integer\n");
                return false;
            }

            uid = (uid_t)v;

            if (uid == 4294967295) { // so getpwent doesn't wrap
                print_stderr("config data $.users[].uid has invalid value\n");
                return false;
            }
        } else {
            print_stderr("config data $.users[].uid missing\n");
            return false;
        }

        if (u.contains("group")) {
            auto& v = u.at("group");

            if (v.type() != json::value_t::string) {
                print_stderr("config data $.users[].group was not a string\n");
                return false;
            }

            auto it = group_lookup.find((string)v);

            if (it == group_lookup.end()) {
                print_stderr("config data $.users[].group referred to unknown group {}\n", string_view((string)v));
                return false;
            }

            gid = it->second;
        } else {
            print_stderr("config data $.users[].group missing\n");
            return false;
        }

        if (u.contains("privileges")) {
            auto& v = u.at("privileges");

            if (v.type() != json::value_t::array) {
                print_stderr("config data $.users[].privileges was not an array\n");
                return false;
            }

            for (const auto& p : v) {
                if (p.type() != json::value_t::string) {
                    print_stderr("config data $.users[].privileges[] was not a string\n");
                    return false;
                }

                auto priv = lookup_privilege((string)p);
                if (!priv) {
                    print_stderr("config data $.users[].privileges[] had unknown value \"{}\"\n", string_view((string)p));
                    return false;
                }

                for (size_t i = 0; i < privs.size(); i++) {
                    if (privs[i].LowPart == priv->LowPart && privs[i].HighPart == priv->HighPart) {
                        print_stderr("config data $.users[].privileges[] had duplicate value\n");
                        return false;
                    }
                }

                privs.emplace_back(*priv);
            }
        }

        auto s = user{
            .name = name,
            .dir = dir,
            .shell = shell,
            .gid = gid,
            .groups = {},
            .password = "",
            .privs = privs,
        };

        if (users.contains(uid)) {
            print_stderr("config data $.users contains multiple entries with uid {}\n", uid);
            return false;
        }

        if (user_lookup.contains(name)) {
            print_stderr("config data $.users contains multiple entries called {}\n", string_view(name));
            return false;
        }

        users.emplace(uid, s);
        user_lookup.emplace(name, uid);
    }

    return true;
}

static bool load_services(const json& j) {
    auto sj = j.find("services");

    if (sj == j.end())
        return true;

    if (sj->type() != json::value_t::object) {
        print_stderr("config data $.services was not an object\n");
        return false;
    }

    for (const auto& el : sj->items()) {
        string command, service_stdin, service_stdout, service_stderr;
        bool enabled;
        service_type type;
        vector<LUID> privs;

        const auto& name = el.key();
        const auto& s = el.value();

        if (s.type() != json::value_t::object) {
            print_stderr("config data $.services[] was not an object\n");
            return false;
        }

        if (s.contains("type")) {
            auto& v = s.at("type");

            if (v.type() != json::value_t::string) {
                print_stderr("config data $.services[].type was not a string\n");
                return false;
            }

            if ((string)v == "daemon")
                type = service_type::daemon;
            else if ((string)v == "mount")
                type = service_type::mount;
            else {
                print_stderr("config data $.services[].type was an unrecognized value\n");
                return false;
            }
        } else {
            print_stderr("config data $.services[].type missing\n");
            return false;
        }

        if (s.contains("enabled")) {
            auto& v = s.at("enabled");

            if (v.type() != json::value_t::boolean) {
                print_stderr("config data $.services[].enabled was not a boolean\n");
                return false;
            }

            enabled = (bool)v;
        } else {
            print_stderr("config data $.services[].enabled missing\n");
            return false;
        }

        switch (type) {
            case service_type::daemon: {
                if (s.contains("command")) {
                    auto& v = s.at("command");

                    if (v.type() != json::value_t::string) {
                        print_stderr("config data $.services[].command was not a string\n");
                        return false;
                    }

                    command = (string)v;

                    if (command.empty()) {
                        print_stderr("config data $.services[].command was an empty string\n");
                        return false;
                    }
                } else {
                    print_stderr("config data $.services[].command missing\n");
                    return false;
                }

                if (s.contains("privileges")) {
                    auto& v = s.at("privileges");

                    if (v.type() != json::value_t::array) {
                        print_stderr("config data $.services[].privileges was not an array\n");
                        return false;
                    }

                    for (const auto& p : v) {
                        if (p.type() != json::value_t::string) {
                            print_stderr("config data $.services[].privileges[] was not a string\n");
                            return false;
                        }

                        auto priv = lookup_privilege((string)p);
                        if (!priv) {
                            print_stderr("config data $.services[].privileges[] had unknown value \"{}\"\n", string_view((string)p));
                            return false;
                        }

                        for (size_t i = 0; i < privs.size(); i++) {
                            if (privs[i].LowPart == priv->LowPart && privs[i].HighPart == priv->HighPart) {
                                print_stderr("config data $.services[].privileges[] had duplicate value\n");
                                return false;
                            }
                        }

                        privs.emplace_back(*priv);
                    }
                }

                if (s.contains("stdin")) {
                    auto& v = s.at("stdin");

                    if (v.type() != json::value_t::string) {
                        print_stderr("config data $.services[].stdin was not a string\n");
                        return false;
                    }

                    service_stdin = (string)v;

                    if (service_stdin.empty()) {
                        print_stderr("config data $.services[].stdin was an empty string\n");
                        return false;
                    }
                }

                if (s.contains("stdout")) {
                    auto& v = s.at("stdout");

                    if (v.type() != json::value_t::string) {
                        print_stderr("config data $.services[].stdout was not a string\n");
                        return false;
                    }

                    service_stdout = (string)v;

                    if (service_stdout.empty()) {
                        print_stderr("config data $.services[].stdout was an empty string\n");
                        return false;
                    }
                }

                if (s.contains("stderr")) {
                    auto& v = s.at("stderr");

                    if (v.type() != json::value_t::string) {
                        print_stderr("config data $.services[].stderr was not a string\n");
                        return false;
                    }

                    service_stderr = (string)v;

                    if (service_stderr.empty()) {
                        print_stderr("config data $.services[].stderr was an empty string\n");
                        return false;
                    }
                }

                service serv;

                serv.enabled = enabled;
                serv.type = type;
                serv.daemon.command = command;
                serv.daemon.privs = privs;
                serv.daemon.service_stdin = service_stdin;
                serv.daemon.service_stdout = service_stdout;
                serv.daemon.service_stderr = service_stderr;
                services.emplace(name, move(serv));

                break;
            }

            case service_type::mount: {
                string block_device, directory, filesystem;

                if (s.contains("block_device")) {
                    auto& v = s.at("block_device");

                    if (v.type() != json::value_t::string) {
                        print_stderr("config data $.services[].block_device was not a string\n");
                        return false;
                    }

                    block_device = (string)v;

                    if (block_device.empty()) {
                        print_stderr("config data $.services[].block_device was an empty string\n");
                        return false;
                    }
                } else {
                    print_stderr("config data $.services[].block_device missing\n");
                    return false;
                }

                if (s.contains("directory")) {
                    auto& v = s.at("directory");

                    if (v.type() != json::value_t::string) {
                        print_stderr("config data $.services[].directory was not a string\n");
                        return false;
                    }

                    directory = (string)v;

                    if (directory.empty()) {
                        print_stderr("config data $.services[].directory was an empty string\n");
                        return false;
                    }
                } else {
                    print_stderr("config data $.services[].directory missing\n");
                    return false;
                }

                if (s.contains("filesystem")) {
                    auto& v = s.at("filesystem");

                    if (v.type() != json::value_t::string) {
                        print_stderr("config data $.services[].filesystem was not a string\n");
                        return false;
                    }

                    filesystem = (string)v;

                    if (filesystem.empty()) {
                        print_stderr("config data $.services[].filesystem was an empty string\n");
                        return false;
                    }
                } else {
                    print_stderr("config data $.services[].filesystem missing\n");
                    return false;
                }

                service serv;

                serv.enabled = enabled;
                serv.type = type;
                serv.mount.block_device = block_device;
                serv.mount.directory = directory;
                serv.mount.filesystem = filesystem;
                services.emplace(name, move(serv));

                break;
            }
        }
    }

    return true;
}

static bool resolve_group_members(const map<gid_t, vector<string>>& group_members) {
    for (auto& [gid, g] : groups) {
        auto& m = group_members.at(gid);

        g.members.reserve(m.size());

        for (const auto& name : m) {
            auto it = user_lookup.find(name);

            if (it == user_lookup.end()) {
                print_stderr("group {} has unknown member {}\n",
                             string_view(g.name), string_view(name));
                return false;
            }

            for (auto uid : g.members) {
                if (uid == it->second) {
                    print_stderr("group {} has member {} multiple times\n",
                                 string_view(g.name), string_view(name));
                    return false;
                }
            }

            g.members.push_back(it->second);
            users.at(it->second).groups.push_back(gid);
        }
    }

    return true;
}

static bool load_config() {
    NTSTATUS status;
    UNICODE_STRING us;
    OBJECT_ATTRIBUTES oa;
    IO_STATUS_BLOCK iosb;
    FILE_STANDARD_INFORMATION fsi;
    unique_handle section;
    void* addr;
    size_t size;
    map<gid_t, vector<string>> group_members;

    // FIXME - if file not found or malformed, read backup version instead
    // FIXME - only use default if no valid config and no valid backup

    static const u16string_view config_file = u"/etc/config";

    if (auto ret = mkdir("/etc", 0755); ret == -1) {
        if (*_errno() != EEXIST) {
            print_stderr("mkdir returned {} for /etc (errno {})\n", ret,
                         errno_to_string_view(*_errno()));
            return false;
        }
    }

    us.Length = us.MaximumLength = (uint16_t)(config_file.size() * sizeof(char16_t));
    us.Buffer = (char16_t*)config_file.data();

    memset(&oa, 0, sizeof(oa));
    oa.Length = sizeof(OBJECT_ATTRIBUTES);
    oa.ObjectName = &us;

    {
        HANDLE h;

        status = NtCreateFile(&h, FILE_READ_DATA | FILE_WRITE_DATA | DELETE,
                              &oa, &iosb, nullptr, 0, FILE_SHARE_READ,
                              FILE_OPEN_IF, 0, nullptr, 0);
        if (!success(status)) {
            print_stderr("NtCreateFile returned {} for {}\n", status, config_file);
            return false;
        }

        config_file_handle.reset(h);
    }

    if (iosb.Information == FILE_CREATED) {
        auto data = default_config;

        while (true) {
            status = NtWriteFile(config_file_handle.get(), 0, nullptr, nullptr,
                                 &iosb, data.data(), (uint32_t)data.size(),
                                 nullptr, nullptr);
            if (status == nt_status::USER_APC || status == nt_status::ALERTED)
                continue;
            else if (!success(status)) {
                print_stderr("NtWriteFile returned {}\n", status);
                return false;
            }

            if (iosb.Information == data.size())
                break;

            data = data.substr(iosb.Information);
        }
    }

    status = NtQueryInformationFile(config_file_handle.get(), &iosb, &fsi, sizeof(fsi),
                                    FILE_INFORMATION_CLASS::StandardInformation);
    if (!success(status)) {
        print_stderr("NtQueryInformationFile returned {}\n", status);
        return false;
    }

    {
        HANDLE h;

        status = NtCreateSection(&h, SECTION_MAP_READ, nullptr, nullptr,
                                 PAGE_READONLY, SEC_COMMIT, config_file_handle.get());
        if (!success(status)) {
            print_stderr("NtCreateSection returned {}\n", status);
            return false;
        }

        section.reset(h);
    }

    addr = nullptr;
    size = 0;

    status = NtMapViewOfSection(section.get(), NtCurrentProcess(), &addr, 0, 0,
                                nullptr, &size, SECTION_INHERIT::ViewUnmap,
                                0, PAGE_READONLY);

    if (!success(status)) {
        print_stderr("NtMapViewOfSection returned {}\n", status);
        return false;
    }

    string_view config_data((char*)addr, fsi.EndOfFile.QuadPart);

    config_json = json::parse(config_data, nullptr, false);

    if (config_json.is_discarded()) {
        // FIXME - replace with default

        print_stderr("json::parse failed for config file\n");

        status = NtUnmapViewOfSection(NtCurrentProcess(), addr);
        if (!success(status))
            print_stderr("NtUnmapViewOfSection returned {}\n", status);

        return false;
    }

    status = NtUnmapViewOfSection(NtCurrentProcess(), addr);
    if (!success(status))
        print_stderr("NtUnmapViewOfSection returned {}\n", status);

    // FIXME - use schema to validate

    if (config_json.type() != json::value_t::object) {
        print_stderr("config data $ was not an object\n");
        return false;
    }

    if (!load_groups(config_json, group_members))
        return false;

    if (!load_users(config_json))
        return false;

    if (!load_services(config_json))
        return false;

    if (!resolve_group_members(group_members))
        return false;

    for (const auto& [uid, u] : users) {
        const auto& g = groups.at(u.gid);
        bool found = false;

        for (auto m : g.members) {
            if (m == uid) {
                found = true;
                break;
            }
        }

        if (!found) {
            print_stderr("user {} had primary group of {} despite not being a member\n",
                         string_view(u.name), string_view(g.name));
            return false;
        }
    }

    return true;
}

static bool load_secrets() {
    NTSTATUS status;
    UNICODE_STRING us;
    OBJECT_ATTRIBUTES oa;
    IO_STATUS_BLOCK iosb;
    FILE_STANDARD_INFORMATION fsi;
    unique_handle section;
    void* addr;
    size_t size;

    static const u16string_view secrets_file = u"/etc/secrets";

    us.Length = us.MaximumLength = (uint16_t)(secrets_file.size() * sizeof(char16_t));
    us.Buffer = (char16_t*)secrets_file.data();

    memset(&oa, 0, sizeof(oa));
    oa.Length = sizeof(OBJECT_ATTRIBUTES);
    oa.ObjectName = &us;

    {
        HANDLE h;

        status = NtCreateFile(&h, FILE_READ_DATA | FILE_WRITE_DATA | DELETE, &oa,
                              &iosb, nullptr, 0, 0, FILE_OPEN, 0, nullptr, 0);
        if (!success(status)) {
            if (status != nt_status::OBJECT_NAME_NOT_FOUND)
                print_stderr("NtCreateFile returned {} for {}\n", status, secrets_file);

            return false;
        }

        secrets_file_handle.reset(h);
    }

    status = NtQueryInformationFile(secrets_file_handle.get(), &iosb, &fsi, sizeof(fsi),
                                    FILE_INFORMATION_CLASS::StandardInformation);
    if (!success(status)) {
        print_stderr("NtQueryInformationFile returned {}\n", status);
        return false;
    }

    {
        HANDLE h;

        status = NtCreateSection(&h, SECTION_MAP_READ, nullptr, nullptr,
                                 PAGE_READONLY, SEC_COMMIT,
                                 secrets_file_handle.get());
        if (!success(status)) {
            print_stderr("NtCreateSection returned {}\n", status);
            return false;
        }

        section.reset(h);
    }

    addr = nullptr;
    size = 0;

    status = NtMapViewOfSection(section.get(), NtCurrentProcess(), &addr, 0, 0,
                                nullptr, &size, SECTION_INHERIT::ViewUnmap,
                                0, PAGE_READONLY);

    if (!success(status)) {
        print_stderr("NtMapViewOfSection returned {}\n", status);
        return false;
    }

    string_view secrets_data((char*)addr, fsi.EndOfFile.QuadPart);

    secrets_json = json::parse(secrets_data, nullptr, false);

    if (secrets_json.is_discarded()) {
        print_stderr("json::parse failed for secrets file\n");

        status = NtUnmapViewOfSection(NtCurrentProcess(), addr);
        if (!success(status))
            print_stderr("NtUnmapViewOfSection returned {}\n", status);

        return false;
    }

    status = NtUnmapViewOfSection(NtCurrentProcess(), addr);
    if (!success(status))
        print_stderr("NtUnmapViewOfSection returned {}\n", status);

    if (secrets_json.type() != json::value_t::object) {
        print_stderr("secrets data $ was not an object\n");
        return false;
    }

    if (auto pj = secrets_json.find("passwords"); pj != secrets_json.end()) {
        if (pj->type() != json::value_t::object) {
            print_stderr("secrets data $.passwords was not an object\n");
            return false;
        }

        for (const auto& [key, val] : pj->items()) {
            if (auto it = user_lookup.find(key); it != user_lookup.end()) {
                if (val.type() != json::value_t::string) {
                    print_stderr("secrets data $.passwords[\"{}\"] was not a string\n",
                                 string_view(key));
                    return false;
                }

                users.at(it->second).password = (string)val;
            } else {
                print_stderr("secrets data contains $.passwords entry for unknown user {}\n",
                             string_view(key));
            }
        }
    }

    return true;
}

static string_view get_os_version() {
    const auto& time_page = *(time_page_struct*)TIME_PAGE_BASE;

    auto sv = string_view(time_page.os_version);

    if (auto sp = sv.find(' '); sp != string_view::npos)
        sv = string_view(sv.data() + sp + 1, sv.size() - sp - 1);

    return sv;
}

bool check_privilege(HANDLE token, const LUID& priv) {
    nt_status status;
    uint32_t retlen;
    unique_ptr<uint8_t[]> privsbuf;

    status = NtQueryInformationToken(token, TOKEN_INFORMATION_CLASS::Privileges,
                                     nullptr, 0, &retlen);
    if (status != nt_status::BUFFER_TOO_SMALL) {
        print_stderr("NtQueryInformationToken returned {}\n", status);
        return false;
    }

    privsbuf.reset(new uint8_t[retlen]);
    if (!privsbuf) {
        print_stderr("new failed\n");
        return false;
    }

    auto& privs = *(TOKEN_PRIVILEGES*)privsbuf.get();

    status = NtQueryInformationToken(token, TOKEN_INFORMATION_CLASS::Privileges,
                                     &privs, retlen, &retlen);
    if (!success(status)) {
        print_stderr("NtQueryInformationToken returned {}\n", status);
        return false;
    }

    for (size_t i = 0; i < privs.PrivilegeCount; i++) {
        if (privs.Privileges[i].Luid.LowPart == priv.LowPart &&
            privs.Privileges[i].Luid.HighPart == priv.HighPart) {
            return true;
        }
    }

    return false;
}

bool is_valid_utf8(string_view s) {
    for (size_t i = 0; i < s.size(); i++) {
        if ((uint8_t)s[i] < 0x80)
            continue;

        if ((s[i] & 0xe0) == 0xc0) {
            if (s.size() <= i + 1)
                return false;

            if ((s[i + 1] & 0xc0) != 0x80)
                return false;

            char32_t cp = ((s[i] & 0x1f) << 6) | (s[i + 1] & 0x3f);

            if (cp < 0x80)
                return false;

            i++;
        } else if ((s[i] & 0xf0) == 0xe0) {
            if (s.size() <= i + 2)
                return false;

            if ((s[i + 1] & 0xc0) != 0x80)
                return false;

            if ((s[i + 2] & 0xc0) != 0x80)
                return false;

            char32_t cp = ((s[i] & 0xf) << 12) | ((s[i + 1] & 0x3f) << 6) | (s[i + 2] & 0x3f);

            if ((cp >= 0xd800 && cp <= 0xdfff) || cp < 0x800)
                return false;

            i += 2;
        } else if ((s[i] & 0xf8) == 0xf0) {
            if (s.size() <= i + 3)
                return false;

            if ((s[i + 1] & 0xc0) != 0x80)
                return false;

            if ((s[i + 2] & 0xc0) != 0x80)
                return false;

            if ((s[i + 3] & 0xc0) != 0x80)
                return false;

            char32_t cp = ((s[i] & 0x7) << 18) | ((s[i + 1] & 0x3f) << 12) | ((s[i + 2] & 0x3f) << 6) | (s[i + 3] & 0x3f);

            if (cp < 0x10000 || cp >= 0x110000)
                return false;

            i += 3;
        } else
            return false;
    }

    return true;
}

bool flush_config() {
    nt_status status;
    OBJECT_ATTRIBUTES oa;
    IO_STATUS_BLOCK iosb;
    UNICODE_STRING us;
    unique_handle file;

    static const u16string_view config_file = u"/etc/config";
    static const u16string_view config_file_new = u"/etc/config.new";
    static const u16string_view config_file_backup = u"/etc/config.backup";

    auto data = config_json.dump(4, ' ', false, json::error_handler_t::replace);

    us.Length = us.MaximumLength = (uint16_t)(config_file_new.size() * sizeof(char16_t));
    us.Buffer = (char16_t*)config_file_new.data();

    memset(&oa, 0, sizeof(oa));
    oa.Length = sizeof(OBJECT_ATTRIBUTES);
    oa.ObjectName = &us;

    // create new file

    {
        HANDLE h;

        status = NtCreateFile(&h, FILE_READ_DATA | FILE_WRITE_DATA | DELETE | SYNCHRONIZE,
                              &oa, &iosb, nullptr, 0, FILE_SHARE_READ,
                              FILE_OVERWRITE_IF, FILE_SYNCHRONOUS_IO_ALERT, nullptr, 0);
        if (!success(status)) {
            print_stderr("NtCreateFile returned {} for {}\n", status,
                         config_file_new);
            return false;
        }

        file.reset(h);
    }

    // write into new file

    auto sv = string_view(data);

    while (!sv.empty()) {
        status = NtWriteFile(file.get(), 0, nullptr, nullptr, &iosb, sv.data(),
                             (uint32_t)sv.size(), nullptr, nullptr);
        if (!success(status)) {
            print_stderr("NtWriteFile returned {} while writing to {}\n",
                         status, config_file_new);
            return false;
        }

        if (iosb.Information == sv.size())
            break;

        sv = string_view(sv.data() + iosb.Information,
                         sv.size() - iosb.Information);
    }

    // FIXME - fsync

    // rename /etc/config to /etc/config.backup

    {
        unique_ptr<uint8_t[]> buf;

        auto len = offsetof(FILE_RENAME_INFORMATION, FileName) + (config_file_backup.size() * sizeof(char16_t));

        buf.reset(new uint8_t[len]);
        if (!buf) {
            print_stderr("new failed\n");
            return false;
        }

        auto& fri = *(FILE_RENAME_INFORMATION*)buf.get();

        fri.ReplaceIfExists = true;
        fri.RootDirectory = 0;
        fri.FileNameLength = (uint32_t)(config_file_backup.size() * sizeof(char16_t));
        memcpy(fri.FileName, config_file_backup.data(),
               config_file_backup.size() * sizeof(char16_t));

        status = NtSetInformationFile(config_file_handle.get(), &iosb, &fri, (uint32_t)len,
                                      FILE_INFORMATION_CLASS::RenameInformation);
        if (!success(status)) {
            print_stderr("NtSetInformationFile returned {} when renaming {} to {}\n",
                         status, config_file, config_file_backup);
            return false;
        }
    }

    // rename /etc/config.new to /etc/config

    {
        unique_ptr<uint8_t[]> buf;

        auto len = offsetof(FILE_RENAME_INFORMATION, FileName) + (config_file.size() * sizeof(char16_t));

        buf.reset(new uint8_t[len]);
        if (!buf) {
            print_stderr("new failed\n");
            return false;
        }

        auto& fri = *(FILE_RENAME_INFORMATION*)buf.get();

        fri.ReplaceIfExists = true;
        fri.RootDirectory = 0;
        fri.FileNameLength = (uint32_t)(config_file.size() * sizeof(char16_t));
        memcpy(fri.FileName, config_file.data(),
               config_file.size() * sizeof(char16_t));

        status = NtSetInformationFile(file.get(), &iosb, &fri, (uint32_t)len,
                                      FILE_INFORMATION_CLASS::RenameInformation);
        if (!success(status)) {
            print_stderr("NtSetInformationFile returned {} when renaming {} to {}\n",
                         status, config_file_new, config_file);
            return false;
        }
    }

    swap(config_file_handle, file);

    return true;
}

int main(int argc, char** argv) {
    auto& peb = *NtCurrentTeb()->ProcessEnvironmentBlock;
    bool serial_mode = false;
    unique_handle init_done_event, init_pipe, init_pipe_client;
    HANDLE orig_stdout = peb.ProcessParameters->StandardOutput;
    HANDLE orig_stderr = peb.ProcessParameters->StandardError;
    string_view console_device;

    for (int i = 1; i < argc; i++) {
        static const string_view search = "console=";

        string_view sv = argv[i];

        if (sv.size() >= search.size() && !memcmp(sv.data(), search.data(), search.size())) {
            serial_mode = true;
            console_device = string_view(sv.data() + search.size(),
                                         sv.size() - search.size());
            break;
        }
    }

    mount_dev();

    {
        HANDLE h;
        OBJECT_ATTRIBUTES oa;
        UNICODE_STRING us;
        nt_status status;
        IO_STATUS_BLOCK iosb;

        static constexpr u16string_view pipe_name = u"/dev/init_pipe";

        us.Buffer = (char16_t*)pipe_name.data();
        us.Length = us.MaximumLength = pipe_name.size() * sizeof(char16_t);

        memset(&oa, 0, sizeof(oa));
        oa.Length = sizeof(oa);
        oa.ObjectName = &us;

        status = NtCreateNamedPipeFile(&h, FILE_WRITE_DATA | SYNCHRONIZE, &oa, &iosb,
                                       FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                                       FILE_CREATE, 0, 0, 0, 0, 1, 0, 0, nullptr);
        if (!success(status)) {
            print_stderr("NtCreateNamedPipeFile returned {}\n", status);
            return 1;
        }

        init_pipe.reset(h);

        peb.ProcessParameters->StandardOutput = init_pipe.get();
        peb.ProcessParameters->StandardError = init_pipe.get();

        status = NtOpenFile(&h, FILE_READ_DATA | SYNCHRONIZE, &oa, &iosb,
                            FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                            0);
        if (!success(status)) {
            print_stderr("NtOpenFile returned {}\n", status);
            return 1;
        }

        init_pipe_client.reset(h);
    }

    {
        HANDLE h;
        OBJECT_ATTRIBUTES oa;
        UNICODE_STRING us;

        static constexpr u16string_view name = u"/dev/init_done_event";

        us.Buffer = (char16_t*)name.data();
        us.Length = us.MaximumLength = name.size() * sizeof(char16_t);

        memset(&oa, 0, sizeof(oa));
        oa.Length = sizeof(oa);
        oa.ObjectName = &us;

        auto status = NtCreateEvent(&h, SYNCHRONIZE | EVENT_MODIFY_STATE,
                                    &oa, EVENT_TYPE::NotificationEvent,
                                    false);
        if (!success(status)) {
            print_stderr("NtCreateEvent returned {}\n", status);
            return 1;
        }

        init_done_event.reset(h);
    }

    {
        HANDLE h;

        auto status = NtCreateEvent(&h, SYNCHRONIZE | EVENT_MODIFY_STATE,
                                    nullptr, EVENT_TYPE::NotificationEvent,
                                    false);
        if (!success(status)) {
            print_stderr("NtCreateEvent returned {}\n", status);
            return 1;
        }

        log_started_event.reset(h);
    }

    {
        HANDLE h;

        auto status = NtCreateEvent(&h, SYNCHRONIZE | EVENT_MODIFY_STATE,
                                    nullptr, EVENT_TYPE::NotificationEvent,
                                    false);
        if (!success(status)) {
            print_stderr("NtCreateEvent returned {}\n", status);
            return 1;
        }

        security_thread_started_event.reset(h);
    }

    {
        HANDLE h;

        auto status = NtCreateEvent(&h, SYNCHRONIZE | EVENT_MODIFY_STATE,
                                    nullptr, EVENT_TYPE::NotificationEvent,
                                    false);
        if (!success(status)) {
            print_stderr("NtCreateEvent returned {}\n", status);
            return 1;
        }

        services_thread_started_event.reset(h);
    }

    {
        unique_handle h;

        auto status = create_thread(power_button_thread, nullptr, h);
        if (!success(status))
            print_stderr("create_thread returned {}\n", status);
    }

    // FIXME - try to load from /etc/config.backup if this fails
    if (!load_config())
        return 1;

    // FIXME - try to load from /etc/secrets.backup if this fails
    if (!load_secrets())
        secrets_json = json::object();

    {
        unique_handle h;

        auto status = create_thread(log_thread, nullptr, h);
        if (!success(status))
            print_stderr("create_thread returned {}\n", status);
    }

    {
        unique_handle h;

        auto status = create_thread(security_thread, nullptr, h);
        if (!success(status))
            print_stderr("create_thread returned {}\n", status);
    }

    {
        unique_handle h;

        auto status = create_thread(services_thread, nullptr, h);
        if (!success(status))
            print_stderr("create_thread returned {}\n", status);
    }

    {
        unique_handle h;

        auto status = create_thread(keyboard_thread, nullptr, h);
        if (!success(status))
            print_stderr("create_thread returned {}\n", status);
    }

    while (true) {
        array<HANDLE, 3> h;

        h[0] = log_started_event.get();
        h[1] = security_thread_started_event.get();
        h[2] = services_thread_started_event.get();

        auto status = NtWaitForMultipleObjects(h.size(), h.data(), false, false,
                                               nullptr);
        if (status == nt_status::USER_APC)
            continue;
        else if (!success(status)) {
            print_stderr("NtWaitForMultipleObjects returned {}\n", status);
            return 1;
        }

        break;
    }

    prepare_environment();

    token = create_token();
    if (!token)
        return 1;

    start_services(console_device);
    print("Welcome to \e[1mMoxnox\e[m \U0001f98a (version {})\n\n", get_os_version());

    NtSetEvent(init_done_event.get(), nullptr);

    while (true) {
        nt_status status;
        unique_handle proc, thread;

        if (serial_mode) {
            // FIXME - get usercon printing init's messages in serial mode
            status = create_process(u"/bin/usercon.exe", u"usercon.exe serial",
                                    environment.data(), nullopt, orig_stdout,
                                    orig_stderr, proc, thread, token);
        } else {
            status = create_process(u"/bin/usercon.exe", u"usercon.exe",
                                    environment.data(), init_pipe_client.get(),
                                    nullopt, nullopt, proc, thread, token);
        }

        if (!success(status)) {
            if (status == nt_status::SYSTEM_SHUTDOWN) {
                while (true) {
                    NtDelayExecution(false, nullptr);
                }
            }

            print_stderr("create_process returned {}\n", status);

            continue;
        }

        do {
            status = NtWaitForSingleObject(proc.get(), true, nullptr);

            if (status == nt_status::ALERTED)
                continue;

            if (!success(status)) {
                print_stderr("NtWaitForSingleObject returned {}\n", status);
                break;
            }

            break;
        } while (true);
    }
}
