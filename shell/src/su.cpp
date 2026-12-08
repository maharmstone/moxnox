// SPDX-License-Identifier: GPL-2.0-only
#include <string_view>
#include <map>
#include <memory>
#include <span>
#include <algorithm>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <pwd.h>
#include <termios.h>
#include <getopt.h>

import nt;
import ntdll;
import unique_handle;
import print;
import pagesize;
import secctl;
import unique_fd;
import moxnox_ioctls;
import ucrtbase;
import unicode;

#undef errno
import errno;

using namespace std;

static const LUID logon_privilege{1, 0x4d784e78};

static const LUID tcb_privilege{7, 0};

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

static nt_status create_process(u16string_view exe, u16string_view cmdline,
                                const char16_t* environment,
                                unique_handle& proc, HANDLE token) {
    HANDLE h, stdinh = 0, stdouth, stderrh, curdirh = 0;
    HANDLE orig_stdin, orig_stdout, orig_stderr;
    unique_handle file, sect, thread;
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

    status = NtOpenFile(&h, FILE_READ_DATA, &oa, &iosb, 0,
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

    status = NtCreateProcess(&h, PROCESS_TERMINATE | PROCESS_CREATE_THREAD |
                             PROCESS_VM_OPERATION | PROCESS_VM_READ | PROCESS_VM_WRITE |
                             PROCESS_DUP_HANDLE | PROCESS_SET_INFORMATION |
                             PROCESS_QUERY_LIMITED_INFORMATION | SYNCHRONIZE,
                             nullptr, NtCurrentProcess(), false, sect.get(),
                             0, token);
    if (!success(status))
        return status;

    proc.reset(h);

    // duplicate handles

    orig_stdin = peb->ProcessParameters->StandardInput;
    orig_stdout = peb->ProcessParameters->StandardOutput;
    orig_stderr = peb->ProcessParameters->StandardError;

    status = NtDuplicateObject(NtCurrentProcess(), orig_stdin,
                               proc.get(), &stdinh, 0, 0,
                               DUPLICATE_SAME_ATTRIBUTES | DUPLICATE_SAME_ACCESS);
    if (!success(status))
        return status;

    status = NtDuplicateObject(NtCurrentProcess(), orig_stdout,
                               proc.get(), &stdouth, 0, 0,
                               DUPLICATE_SAME_ATTRIBUTES | DUPLICATE_SAME_ACCESS);
    if (!success(status))
        return status;

    status = NtDuplicateObject(NtCurrentProcess(), orig_stderr,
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

    // copy current directory string

    params.CurrentDirectory.DosPath.Length = min(params.CurrentDirectory.DosPath.MaximumLength,
                                                 peb->ProcessParameters->CurrentDirectory.DosPath.Length);

    status = NtWriteVirtualMemory(proc.get(), params.CurrentDirectory.DosPath.Buffer,
                                  peb->ProcessParameters->CurrentDirectory.DosPath.Buffer,
                                  params.CurrentDirectory.DosPath.Length, nullptr);
    if (!success(status))
        return status;

    // allocate misc block

    size_t misc_block_size = (cmdline.size() + 1) * sizeof(char16_t);
    unique_ptr<uint8_t[]> misc_block;
    void* proc_misc_block = nullptr;

    {
        auto environment_size = calc_environment_size(environment);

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

        memcpy(ptr, environment, environment_size);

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

static unique_handle get_login_token(uid_t uid, string_view password) {
    unique_fd sock;
    sockaddr_un un;
    unique_ptr<uint8_t[]> buf;
    uint8_t reply[PAGE_SIZE];
    MOXNOX_SOCKET_RECVMSG p;
    iovec vec;
    size_t bytes, num_handles;
    HANDLE token;
    IO_STATUS_BLOCK iosb;
    nt_status status;
    unique_handle ret;

    un.sun_family = AF_UNIX;
    strcpy(un.sun_path, SECCTL_SOCKET_PATH);

    if (auto fd = socket(AF_UNIX, SOCK_SEQPACKET, 0); fd < 0) {
        print_stderr("socket failed (errno {})\n", errno_to_string_view(*_errno()));
        return {};
    } else
        sock.reset(fd);

    if (connect(sock.get(), (sockaddr*)&un, sizeof(un))) {
        print_stderr("connect failed (errno {})\n", errno_to_string_view(*_errno()));
        return {};
    }

    buf.reset(new uint8_t[offsetof(login_request, password) + password.size()]);
    if (!buf) {
        print_stderr("new failed\n");
        return {};
    }

    auto& req = *(login_request*)buf.get();

    req.type = secctl_type::login_request;
    req.uid = uid;
    memcpy(req.password, password.data(), password.size());

    if (auto ret = send(sock.get(), (char*)&req, (int)(offsetof(login_request, password) + password.size()), 0); ret < 0) {
        print_stderr("send failed (errno {})\n", errno_to_string_view(*_errno()));
        return {};
    }

    vec.iov_base = reply;
    vec.iov_len = sizeof(reply);

    num_handles = 1;

    p.vec = &vec;
    p.vec_count = 1;
    p.flags = 0;
    p.from = nullptr;
    p.fromlen = nullptr;
    p.recv_bytes = &bytes;
    p.num_handles = &num_handles;
    p.handles = &token;

    auto sockh = _get_osfhandle(sock.get());
    if (sockh == -1) {
        print_stderr("failed to get HANDLE for socket\n");
        return {};
    }

    while (true) {
        status = NtDeviceIoControlFile((HANDLE)sockh, 0, nullptr, nullptr, &iosb,
                                       IOCTL_MOXNOX_SOCKET_RECVMSG, &p,
                                       sizeof(MOXNOX_SOCKET_RECVMSG), nullptr, 0);
        if ((status == nt_status::USER_APC && bytes == 0) || status == nt_status::ALERTED)
            continue;
        else if (!success(status)) {
            print_stderr("IOCTL_MOXNOX_SOCKET_RECVMSG returned {}\n", status);
            return {};
        }

        break;
    }

    if (bytes < sizeof(secctl_msg)) {
        print_stderr("received {} bytes, expected at least {}\n", bytes,
                     sizeof(secctl_msg));
        return {};
    }

    auto& msg = *(secctl_msg*)reply;

    if (num_handles > 0)
        ret = unique_handle{token};

    switch (msg.type) {
        using enum secctl_type;

        case error:
            print_stderr("Unspecified error.\n");
            return {};

        case login_reply_incorrect_password:
            print_stderr("Login incorrect.\n");
            return {};

        case login_reply_success:
            if (num_handles == 0) {
                print_stderr("login succeeded but failed to provide token HANDLE\n");
                return {};
            }

            return ret;

        default:
            print_stderr("Unhandled message type.\n");
            return {};
    }
}

static unique_handle get_login_token_without_password(uid_t uid) {
    unique_fd sock;
    sockaddr_un un;
    uint8_t reply[PAGE_SIZE];
    MOXNOX_SOCKET_RECVMSG p;
    iovec vec;
    size_t bytes, num_handles;
    HANDLE token;
    IO_STATUS_BLOCK iosb;
    nt_status status;
    unique_handle ret;
    login_request_without_password req;

    un.sun_family = AF_UNIX;
    strcpy(un.sun_path, SECCTL_SOCKET_PATH);

    if (auto fd = socket(AF_UNIX, SOCK_SEQPACKET, 0); fd < 0) {
        print_stderr("socket failed (errno {})\n", errno_to_string_view(*_errno()));
        return {};
    } else
        sock.reset(fd);

    if (connect(sock.get(), (sockaddr*)&un, sizeof(un))) {
        print_stderr("connect failed (errno {})\n", errno_to_string_view(*_errno()));
        return {};
    }

    req.type = secctl_type::login_request_without_password;
    req.uid = uid;

    if (auto ret = send(sock.get(), (char*)&req, (int)sizeof(req), 0); ret < 0) {
        print_stderr("send failed (errno {})\n", errno_to_string_view(*_errno()));
        return {};
    }

    vec.iov_base = reply;
    vec.iov_len = sizeof(reply);

    num_handles = 1;

    p.vec = &vec;
    p.vec_count = 1;
    p.flags = 0;
    p.from = nullptr;
    p.fromlen = nullptr;
    p.recv_bytes = &bytes;
    p.num_handles = &num_handles;
    p.handles = &token;

    auto sockh = _get_osfhandle(sock.get());
    if (sockh == -1) {
        print_stderr("failed to get HANDLE for socket\n");
        return {};
    }

    while (true) {
        status = NtDeviceIoControlFile((HANDLE)sockh, 0, nullptr, nullptr, &iosb,
                                       IOCTL_MOXNOX_SOCKET_RECVMSG, &p,
                                       sizeof(MOXNOX_SOCKET_RECVMSG), nullptr, 0);
        if ((status == nt_status::USER_APC && bytes == 0) || status == nt_status::ALERTED)
            continue;
        else if (!success(status)) {
            print_stderr("IOCTL_MOXNOX_SOCKET_RECVMSG returned {}\n", status);
            return {};
        }

        break;
    }

    if (bytes < sizeof(secctl_msg)) {
        print_stderr("received {} bytes, expected at least {}\n", bytes,
                     sizeof(secctl_msg));
        return {};
    }

    auto& msg = *(secctl_msg*)reply;

    if (num_handles > 0)
        ret = unique_handle{token};

    switch (msg.type) {
        using enum secctl_type;

        case error:
            print_stderr("Unspecified error.\n");
            return {};

        case login_reply_success:
            if (num_handles == 0) {
                print_stderr("login succeeded but failed to provide token HANDLE\n");
                return {};
            }

            return ret;

        default:
            print_stderr("Unhandled message type.\n");
            return {};
    }
}

static void prepare_environment(unique_ptr<char16_t[]>& buf, u16string_view home,
                                u16string_view name, u16string_view shell) {
    auto& peb = *NtCurrentTeb()->ProcessEnvironmentBlock;
    size_t len = 0;

    map<u16string_view, u16string_view> vars;

    auto env = (char16_t*)peb.ProcessParameters->Environment;

    while (*env) {
        u16string_view bit(env);

        if (auto eq = bit.find(u'='); eq != u16string_view::npos) {
            auto name = u16string_view(bit.data(), eq);
            auto value = u16string_view(bit.data() + eq + 1, bit.size() - eq - 1);

            vars[name] = value;
        }

        env += bit.size() + 1;
    }

    vars[u"HOME"] = home;
    vars[u"USER"] = name;
    vars[u"SHELL"] = shell;

    for (const auto& v : vars) {
        len += v.first.size() + 1 + v.second.size() + 1;
    }

    len++;

    buf.reset(new char16_t[len]);
    if (!buf) {
        print_stderr("new failed\n");
        return;
    }

    auto ptr = buf.get();

    for (const auto& v : vars) {
        memcpy(ptr, v.first.data(), v.first.size() * sizeof(char16_t));
        ptr += v.first.size();

        *ptr = u'=';
        ptr++;

        memcpy(ptr, v.second.data(), v.second.size() * sizeof(char16_t));
        ptr += v.second.size();

        *ptr = 0;
        ptr++;
    }

    *ptr = 0;
    ptr++;
}

static bool get_user_info(const passwd& pwd, unique_ptr<char16_t[]>& buf,
                          u16string_view& homesv, u16string_view& namesv,
                          u16string_view& shellsv) {
    auto home = string_view(pwd.pw_dir);
    auto homelen = utf8_to_utf16_len(home);

    auto name = string_view(pwd.pw_name);
    auto namelen = utf8_to_utf16_len(name);

    auto shell = string_view(pwd.pw_shell);
    auto shelllen = utf8_to_utf16_len(shell);

    buf.reset(new char16_t[homelen + namelen + shelllen]);
    if (!buf) {
        print_stderr("new failed\n");
        return false;
    }

    utf8_to_utf16(span(buf.get(), homelen), home);
    homesv = u16string_view(buf.get(), homelen);

    utf8_to_utf16(span(buf.get() + homelen, namelen), name);
    namesv = u16string_view(buf.get() + homelen, namelen);

    utf8_to_utf16(span(buf.get() + homelen + namelen, shelllen), shell);
    shellsv = u16string_view(buf.get() + homelen + namelen, shelllen);

    return true;
}

static void enable_echoing(bool enable) {
    auto& peb = *NtCurrentTeb()->ProcessEnvironmentBlock;
    IO_STATUS_BLOCK iosb;
    termios term;
    nt_status status;

    status = NtDeviceIoControlFile(peb.ProcessParameters->StandardInput, 0,
                                   nullptr, nullptr, &iosb,
                                   IOCTL_MOXNOX_PTY_TCGETATTR, nullptr, 0,
                                   &term, sizeof(term));
    if (!success(status)) {
        print_stderr("IOCTL_MOXNOX_PTY_TCGETATTR returned {}\n", status);
        return;
    }

    if (enable)
        term.c_lflag |= ECHO;
    else
        term.c_lflag &= ~((tcflag_t)ECHO);

    status = NtDeviceIoControlFile(peb.ProcessParameters->StandardInput, 0,
                                   nullptr, nullptr, &iosb,
                                   IOCTL_MOXNOX_PTY_TCSETATTR, &term,
                                   sizeof(term), nullptr, 0);
    if (!success(status)) {
        print_stderr("IOCTL_MOXNOX_PTY_TCSETATTR returned {}\n", status);
        return;
    }
}

static bool check_privileges(bool& has_logon_privilege, bool& has_tcb_privilege) {
    nt_status status;
    uint32_t retlen;
    unique_ptr<uint8_t[]> privsbuf;

    status = NtQueryInformationToken(NtCurrentThreadEffectiveToken(),
                                     TOKEN_INFORMATION_CLASS::Privileges,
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

    status = NtQueryInformationToken(NtCurrentThreadEffectiveToken(),
                                     TOKEN_INFORMATION_CLASS::Privileges,
                                     &privs, retlen, &retlen);
    if (!success(status)) {
        print_stderr("NtQueryInformationToken returned {}\n", status);
        return false;
    }

    for (size_t i = 0; i < privs.PrivilegeCount; i++) {
        if (privs.Privileges[i].Luid.LowPart == logon_privilege.LowPart &&
            privs.Privileges[i].Luid.HighPart == logon_privilege.HighPart) {
            has_logon_privilege = true;
        } else if (privs.Privileges[i].Luid.LowPart == tcb_privilege.LowPart &&
                   privs.Privileges[i].Luid.HighPart == tcb_privilege.HighPart) {
            has_tcb_privilege = true;
        }
    }

    return true;
}

int main(int argc, char** argv) {
    auto& peb = *NtCurrentTeb()->ProcessEnvironmentBlock;
    nt_status status;
    unique_handle proc, token;
    passwd pwd, *pwdres;
    unique_ptr<char16_t[]> buf, envbuf;
    u16string_view u16home, u16name, u16shell;
    IO_STATUS_BLOCK iosb;
    size_t bytes = 0;
    char pwdbuf[1024];
    char password[256];
    int ret;
    const char* username = "root";
    bool has_logon_privilege = false, has_tcb_privilege = false;

    if (!check_privileges(has_logon_privilege, has_tcb_privilege))
        return 1;

    if (!has_logon_privilege && !has_tcb_privilege) {
        print_stderr("Logon privilege not held (are you a member of the wheel group?).\n");
        return 1;
    }

    static const option options[] = {
        { nullptr, 0, nullptr, 0 }
    };

    while (true) {
        int index;
        auto c = getopt_long(argc, argv, "", options, &index);

        if (c == -1)
            break;

        switch (c) {
            case '?':
                return 1;
        }
    }

    if (optind != argc)
        username = argv[optind];

    ret = getpwnam_r(username, &pwd, pwdbuf, sizeof(pwdbuf), &pwdres);
    if (ret) {
        print_stderr("getpwnam_r returned {}\n", errno_to_string_view(ret));
        return 1;
    } else if (!pwdres) {
        print_stderr("No such user.\n");
        return 1;
    }

    if (!has_tcb_privilege) {
        print("Password: ");

        enable_echoing(false);

        auto sp = span(password, sizeof(password));
        while (!sp.empty()) {
            auto status = NtReadFile(peb.ProcessParameters->StandardInput, 0,
                                    nullptr, nullptr, &iosb, sp.data(),
                                    (uint32_t)sp.size(), nullptr, nullptr);
            if (status == nt_status::ALERTED)
                continue;
            else if (!success(status)) {
                print_stderr("NtReadFile returned {}\n", status);
                return 1;
            }

            bytes += iosb.Information;

            if (iosb.Information >= sp.size())
                break;

            bool nl = false;
            for (size_t i = 0; i < iosb.Information; i++) {
                if (sp[i] == '\n') {
                    nl = true;
                    bytes -= iosb.Information;
                    bytes += i;
                    break;
                }
            }

            if (nl)
                break;

            sp = span(sp.data() + iosb.Information, sp.size() - iosb.Information);
        }

        print("\n");

        enable_echoing(true);

        token = get_login_token(pwdres->pw_uid, string_view(password, bytes));
        if (!token)
            return 1;
    } else {
        token = get_login_token_without_password(pwdres->pw_uid);
        if (!token)
            return 1;
    }

    if (!get_user_info(*pwdres, buf, u16home, u16name, u16shell))
        return 1;

    prepare_environment(envbuf, u16home, u16name, u16shell);

    status = create_process(u16shell, u16shell, envbuf.get(), proc,
                            token.get());
    if (!success(status)) {
        print_stderr("create_process returned {}\n", status);
        return 1;
    }

    while (true) {
        status = NtWaitForSingleObject(proc.get(), false, nullptr);
        if (status == nt_status::USER_APC || status == nt_status::ALERTED)
            continue;
        else if (!success(status)) {
            print_stderr("NtWaitForSingleObject returned {}\n", status);
            return 1;
        }

        break;
    }

    return 0;
}
