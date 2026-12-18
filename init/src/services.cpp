module;

#include <string_view>
#include <span>
#include <memory>
#include <optional>
#include <vector>
#include <list>
#include <mutex>
#include <string.h>
#include <sys/un.h>
#include <sys/stat.h>
#include <poll.h>
#include <fcntl.h>
#include <unistd.h>
#include <nlohmann/json.hpp>

module init;

import print;
import format;
import unicode;
import secctl;
import servctl;
import unique_fd;
import moxnox_ioctls;
import ucrtbase;
import pagesize;

#undef errno
import errno;

using namespace std;
using nlohmann::json;

// init.cpp
extern "C++" json config_json;

static const unsigned int SYSTEM_TIME_RESOLUTION = 10000000; // 100ns

struct servctl_out_msg {
    servctl_out_msg(unique_ptr<uint8_t[]>& data, size_t len) : data(move(data)), len(len) { }
    servctl_out_msg(unique_ptr<uint8_t[]>& data, size_t len, unique_handle& h) : data(move(data)), len(len), h(move(h)) { }

    unique_ptr<uint8_t[]> data;
    size_t len;
    unique_handle h;
};

struct servctl_client {
    servctl_client(int fd) : fd(fd) { }

    unique_fd fd;
    list<servctl_out_msg> out;
};

static unique_handle create_service_token(service& serv, auto& error) {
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

    privsbuf.reset(new uint8_t[offsetof(TOKEN_PRIVILEGES, Privileges) + (serv.daemon.privs.size() * sizeof(LUID_AND_ATTRIBUTES))]);
    if (!privsbuf) {
        error("new failed");
        return unique_handle{};
    }

    auto& privs = *(TOKEN_PRIVILEGES*)privsbuf.get();

    privs.PrivilegeCount = (uint32_t)serv.daemon.privs.size();

    for (size_t i = 0; i < serv.daemon.privs.size(); i++) {
        privs.Privileges[i].Luid = serv.daemon.privs[i];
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
        error("NtCreateToken returned {}", status);
        return unique_handle{};
    }

    return unique_handle{h};
}

static bool open_service_handle(string_view name, bool for_reading,
                                unique_handle& uh, auto& error) {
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
        error("new failed");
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
        error("NtOpenFile returned {}", status);
        return false;
    }

    uh.reset(h);

    return true;
}

static bool start_service(service& serv, auto& error) {
    switch (serv.type) {
        case service_type::daemon: {
            nt_status status;
            unique_handle proc, thread;
            unique_ptr<char16_t[]> cmdlinebuf;
            u16string_view exe;
            unique_handle uhstdin, uhstdout, uhstderr;
            optional<HANDLE> hstdin, hstdout, hstderr;

            auto token = create_service_token(serv, error);
            if (!token)
                return false;

            auto cmdlinelen = utf8_to_utf16_len(serv.daemon.command);

            cmdlinebuf.reset(new char16_t[cmdlinelen]);
            if (!cmdlinebuf) {
                error("new failed");
                return false;
            }

            utf8_to_utf16(span(cmdlinebuf.get(), cmdlinelen), serv.daemon.command);

            auto cmdline = u16string_view(cmdlinebuf.get(), cmdlinelen);

            // FIXME - what if program path contains spaces?
            if (auto sp = cmdline.find(u' '); sp != u16string_view::npos)
                exe = u16string_view(cmdline.data(), sp);
            else
                exe = cmdline;

            if (!serv.daemon.service_stdin.empty()) {
                if (!open_service_handle(serv.daemon.service_stdin, true, uhstdin, error))
                    return false;

                hstdin = uhstdin.get();
            }

            if (!serv.daemon.service_stdout.empty()) {
                if (!open_service_handle(serv.daemon.service_stdout, false, uhstdout, error))
                    return false;

                hstdout = uhstdout.get();
            }

            if (!serv.daemon.service_stderr.empty()) {
                if (!open_service_handle(serv.daemon.service_stderr, false, uhstderr, error))
                    return false;

                hstderr = uhstderr.get();
            }

            status = create_process(exe, cmdline, environment.data(), hstdin, hstdout,
                                    hstderr, proc, thread, token);
            if (!success(status)) {
                error("create_process returned {}", status);
                return false;
            }

            swap(serv.daemon.proc, proc);

            serv.status = service_status::running;
            break;
        }

        case service_type::mount: {
            nt_status status;
            OBJECT_ATTRIBUTES oa;
            UNICODE_STRING us;
            IO_STATUS_BLOCK iosb;
            unique_handle src, dir, vfsctl;
            auto& peb = NtCurrentTeb()->ProcessEnvironmentBlock;

            static constexpr u16string_view vfsctl_path = u"/dev/vfsctl";

            memset(&oa, 0, sizeof(oa));
            oa.Length = sizeof(OBJECT_ATTRIBUTES);
            oa.ObjectName = &us;
            oa.RootDirectory = peb->ProcessParameters->CurrentDirectory.Handle;

            // FIXME - mount options

            // open source

            if (serv.mount.block_device != "none") {
                unique_ptr<char16_t[]> u16;
                HANDLE h;

                auto u16len = utf8_to_utf16_len(serv.mount.block_device);

                u16.reset(new char16_t[u16len]);
                if (!u16) {
                    error("new failed");
                    return false;
                }

                utf8_to_utf16(span(u16.get(), u16len), serv.mount.block_device);

                us.Length = us.MaximumLength = (uint16_t)(u16len * sizeof(char16_t));
                us.Buffer = u16.get();

                // FIXME - no FILE_WRITE_DATA if readonly mount
                status = NtCreateFile(&h, FILE_READ_DATA | FILE_WRITE_DATA, &oa,
                                      &iosb, nullptr, 0,
                                      FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                                      FILE_OPEN, FILE_NON_DIRECTORY_FILE,
                                      nullptr, 0);
                if (success(status))
                    src.reset(h);
                else {
                    error("NtCreateFile returned {} for {}", status,
                          serv.mount.block_device);
                    return false;
                }
            }

            // open directory

            {
                unique_ptr<char16_t[]> u16;
                HANDLE h;

                auto u16len = utf8_to_utf16_len(serv.mount.directory);

                u16.reset(new char16_t[u16len]);
                if (!u16) {
                    error("new failed");
                    return false;
                }

                utf8_to_utf16(span(u16.get(), u16len), serv.mount.directory);

                us.Length = us.MaximumLength = (uint16_t)(u16len * sizeof(char16_t));
                us.Buffer = u16.get();

                status = NtCreateFile(&h, 0, &oa, &iosb, nullptr, 0, 0, FILE_OPEN,
                                      FILE_DIRECTORY_FILE, nullptr, 0);
                if (success(status))
                    dir.reset(h);
                else {
                    error("NtCreateFile returned {} for {}", status,
                          serv.mount.directory);
                    return false;
                }
            }

            // open /dev/vfsctl

            {
                HANDLE h;

                us.Length = us.MaximumLength = vfsctl_path.size() * sizeof(char16_t);
                us.Buffer = (char16_t*)vfsctl_path.data();

                status = NtCreateFile(&h, 0, &oa, &iosb, nullptr, 0, 0, FILE_OPEN,
                                      0, nullptr, 0);
                if (success(status))
                    vfsctl.reset(h);
                else {
                    error("NtCreateFile returned {} for /dev/vfsctl", status);
                    return false;
                }
            }

            {
                unique_ptr<uint8_t[]> buf;

                size_t len = sizeof(MOXNOX_VFSCTL_MOUNT) + serv.mount.filesystem.size();

                buf.reset(new uint8_t[len]);
                if (!buf) {
                    error("new failed");
                    return false;
                }

                auto& m = *(MOXNOX_VFSCTL_MOUNT*)buf.get();

                m.mount_type = sizeof(MOXNOX_VFSCTL_MOUNT);
                m.source = serv.mount.block_device == "none" ? 0 : src.get();
                m.directory = dir.get();
                m.options = 0;

                memcpy((char*)&m + m.mount_type, serv.mount.filesystem.data(),
                       serv.mount.filesystem.size());

                status = NtDeviceIoControlFile(vfsctl.get(), 0, nullptr, nullptr,
                                               &iosb, IOCTL_MOXNOX_VFSCTL_MOUNT,
                                               &m, (uint32_t)len, nullptr, 0);

                if (status == nt_status::UNRECOGNIZED_VOLUME) {
                    error("unrecognized volume");
                    return false;
                } else if (status == nt_status::FS_DRIVER_REQUIRED) {
                    error("unknown filesystem type {}", serv.mount.filesystem);
                    return false;
                } else if (!success(status)) {
                    error("IOCTL_MOXNOX_VFSCTL_MOUNT returned {}", status);
                    return false;
                }
            }

            serv.status = service_status::running;
            break;
        }
    }

    return true;
}

static bool should_skip(const service& serv, string_view console_device) {
    if (console_device.empty())
        return false;

    if (serv.type == service_type::daemon) {
        if (serv.daemon.service_stdin == console_device)
            return true;

        if (serv.daemon.service_stdout == console_device)
            return true;

        if (serv.daemon.service_stderr == console_device)
            return true;
    }

    return false;
}

void start_services(string_view console_device) {
    bool first = true;

    for (auto& [name, serv] : services) {
        auto error = [&serv]<typename... Args>(type_identity_t<checker<type_identity_t<Args>...>> fmt, Args&&... args) {
            char buf[4096];

            auto sp = span(buf, sizeof(buf));

            sp = format_to(sp, fmt.sv, forward_as_tuple(std::forward<Args>(args)...));

            auto sv = string_view(buf, (size_t)(sp.data() - buf));

            print(" ({})\e[9999C\e[9D[ \e[1;31mfailed\e[0m ]\n", sv);

            serv.status = service_status::failed;
        };

        if (serv.enabled) {
            if (first) {
                print("\n");
                first = false;
            }

            if (serv.type == service_type::mount)
                print("Mounting {}...", serv.mount.directory);
            else
                print("Starting {}...", name);

            if (should_skip(serv, console_device))
                print("\e[9999C\e[10D[ skipped ]\n");
             else if (start_service(serv, error))
                print("\e[9999C\e[8D[ \e[32mokay\e[0m ]\n");
        }
    }

    if (!first)
        print("\n");
}

static bool handle_list_request(servctl_client& c, span<const uint8_t> buf) {
    unique_ptr<uint8_t[]> replybuf;

    // FIXME - might need to increase maximum packet size in kernel eventually

    if (buf.size() < sizeof(list_request))
        return false;

    auto len = offsetof(list_reply, buf);

    for (const auto& [name, serv] : services) {
        len += name.size() + 1;
    }

    replybuf.reset(new uint8_t[len]);
    if (!replybuf)
        return false;

    auto& reply = *(list_reply*)replybuf.get();

    reply.type = servctl_type::list_reply;

    auto ptr = reply.buf;

    for (const auto& [name, serv] : services) {
        memcpy(ptr, name.data(), name.size());
        ptr += name.size();
        *ptr = 0;
        ptr++;
    }

    c.out.emplace_back(replybuf, len);

    return true;
}

static bool send_no_such_service_reply(servctl_client& c) {
    unique_ptr<uint8_t[]> replybuf;

    replybuf.reset(new uint8_t[sizeof(no_such_service_reply)]);
    if (!replybuf)
        return false;

    auto& reply = *(no_such_service_reply*)replybuf.get();

    reply.type = servctl_type::no_such_service_reply;

    c.out.emplace_back(replybuf, sizeof(no_such_service_reply));

    return true;
}

static bool handle_query_request(servctl_client& c, span<const uint8_t> buf) {
    unique_ptr<uint8_t[]> replybuf;

    auto& req = *(query_request*)buf.data();
    auto name = string_view(req.name, buf.size() - offsetof(query_request, name));

    auto it = services.find(name);

    if (it == services.end())
        return send_no_such_service_reply(c);

    auto& s = it->second;

    if (s.type == service_type::daemon && s.status == service_status::running) {
        PROCESS_BASIC_INFORMATION pbi;
        nt_status status;
        uint32_t retlen;

        status = NtQueryInformationProcess(s.daemon.proc.get(), PROCESS_INFORMATION_CLASS::BasicInformation,
                                           &pbi, sizeof(pbi), &retlen);
        if (!success(status))
            print_stderr("NtQueryInformationProcess returned {}\n", status);
        else {
            if (pbi.ExitStatus != nt_status::PENDING)
                s.status = service_status::crashed;
        }
    }

    switch (s.type) {
        case service_type::daemon: {
            size_t len = offsetof(query_reply_daemon, buf) + s.daemon.command.size() +
                         s.daemon.service_stdin.size() + s.daemon.service_stdout.size() +
                         s.daemon.service_stderr.size() + (s.daemon.privs.size() * sizeof(LUID));

            replybuf.reset(new uint8_t[len]);
            if (!replybuf)
                return false;

            auto& reply = *(query_reply_daemon*)replybuf.get();

            reply.type = servctl_type::query_reply_daemon;
            reply.status = s.status;
            reply.enabled = s.enabled;
            reply.command_len = s.daemon.command.size();
            reply.stdin_len = s.daemon.service_stdin.size();
            reply.stdout_len = s.daemon.service_stdout.size();
            reply.stderr_len = s.daemon.service_stderr.size();
            reply.num_privileges = s.daemon.privs.size();

            auto ptr = reply.buf;

            memcpy(ptr, s.daemon.command.data(), s.daemon.command.size());
            ptr += s.daemon.command.size();
            memcpy(ptr, s.daemon.service_stdin.data(), s.daemon.service_stdin.size());
            ptr += s.daemon.service_stdin.size();
            memcpy(ptr, s.daemon.service_stdout.data(), s.daemon.service_stdout.size());
            ptr += s.daemon.service_stdout.size();
            memcpy(ptr, s.daemon.service_stderr.data(), s.daemon.service_stderr.size());
            ptr += s.daemon.service_stderr.size();
            memcpy(ptr, s.daemon.privs.data(), s.daemon.privs.size() * sizeof(LUID));

            c.out.emplace_back(replybuf, len);

            break;
        }

        case service_type::mount: {
            size_t len = offsetof(query_reply_mount, buf) + s.mount.block_device.size() +
                         s.mount.directory.size() + s.mount.filesystem.size();

            replybuf.reset(new uint8_t[len]);
            if (!replybuf)
                return false;

            auto& reply = *(query_reply_mount*)replybuf.get();

            reply.type = servctl_type::query_reply_mount;
            reply.status = s.status;
            reply.enabled = s.enabled;
            reply.block_device_len = s.mount.block_device.size();
            reply.directory_len = s.mount.directory.size();
            reply.filesystem_len = s.mount.filesystem.size();

            auto ptr = reply.buf;

            memcpy(ptr, s.mount.block_device.data(), s.mount.block_device.size());
            ptr += s.mount.block_device.size();
            memcpy(ptr, s.mount.directory.data(), s.mount.directory.size());
            ptr += s.mount.directory.size();
            memcpy(ptr, s.mount.filesystem.data(), s.mount.filesystem.size());

            c.out.emplace_back(replybuf, len);

            break;
        }
    }

    return true;
}

static bool send_service_not_running_reply(servctl_client& c) {
    unique_ptr<uint8_t[]> replybuf;

    replybuf.reset(new uint8_t[sizeof(service_not_running_reply)]);
    if (!replybuf)
        return false;

    auto& reply = *(service_not_running_reply*)replybuf.get();

    reply.type = servctl_type::service_not_running_reply;

    c.out.emplace_back(replybuf, sizeof(service_not_running_reply));

    return true;
}

static bool send_stop_reply(servctl_client& c) {
    unique_ptr<uint8_t[]> replybuf;

    replybuf.reset(new uint8_t[sizeof(stop_reply)]);
    if (!replybuf)
        return false;

    auto& reply = *(stop_reply*)replybuf.get();

    reply.type = servctl_type::stop_reply;

    c.out.emplace_back(replybuf, sizeof(stop_reply));

    return true;
}

static bool stop_service(service& s) {
    switch (s.type) {
        case service_type::daemon: {
            nt_status status;
            LARGE_INTEGER timeout;
            int sig;

            sig = SIGTERM;

            status = NtSetInformationProcess(s.daemon.proc.get(), PROCESS_INFORMATION_CLASS::MoxnoxSetPendingSignal,
                                            &sig, sizeof(sig));
            if (!success(status)) {
                print_stderr("NtSetInformationProcess returned {}\n", status);
                return false;
            }

            timeout.QuadPart = -3 * (int64_t)SYSTEM_TIME_RESOLUTION;

            // FIXME - don't wait on main thread
            status = NtWaitForSingleObject(s.daemon.proc.get(), false, &timeout);
            if (!success(status)) {
                // FIXME - if USER_APC or ALERTED go again (but reduce timeout)
                print_stderr("NtWaitForSingleObject returned {}\n", status);
                return false;
            }

            // process ignored SIGTERM, kill it

            if (status == nt_status::TIMEOUT) {
                status = NtTerminateProcess(s.daemon.proc.get(), nt_status::SUCCESS);
                if (!success(status)) {
                    print_stderr("NtTerminateProcess returned {}\n", status);
                    return false;
                }

                while (true) {
                    status = NtWaitForSingleObject(s.daemon.proc.get(), false, nullptr);
                    if (status == nt_status::USER_APC || status == nt_status::ALERTED)
                        continue;
                    else if (!success(status)) {
                        print_stderr("NtWaitForSingleObject returned {}\n", status);
                        return false;
                    }

                    break;
                }
            }

            break;
        }

        case service_type::mount: {
            auto& peb = *NtCurrentTeb()->ProcessEnvironmentBlock;
            nt_status status;
            OBJECT_ATTRIBUTES oa;
            UNICODE_STRING us;
            IO_STATUS_BLOCK iosb;
            unique_handle vfsctl;

            static constexpr u16string_view vfsctl_path = u"/dev/vfsctl";

            memset(&oa, 0, sizeof(oa));
            oa.Length = sizeof(OBJECT_ATTRIBUTES);
            oa.ObjectName = &us;
            oa.RootDirectory = peb.ProcessParameters->CurrentDirectory.Handle;

            // open /dev/vfsctl

            {
                HANDLE h;

                us.Length = us.MaximumLength = vfsctl_path.size() * sizeof(char16_t);
                us.Buffer = (char16_t*)vfsctl_path.data();

                status = NtCreateFile(&h, 0, &oa, &iosb, nullptr, 0, 0, FILE_OPEN,
                                      0, nullptr, 0);
                if (!success(status)) {
                    print_stderr("NtCreateFile returned {} for /dev/vfsctl\n",
                                 status);
                    return false;
                }

                vfsctl.reset(h);
            }

            {
                unique_ptr<uint8_t[]> buf;

                auto len = offsetof(MOXNOX_VFSCTL_UNMOUNT, path) + s.mount.directory.size();

                buf.reset(new uint8_t[len]);
                if (!buf) {
                    print_stderr("new failed\n");
                    return false;
                }

                auto& params = *(MOXNOX_VFSCTL_UNMOUNT*)buf.get();

                params.flags = 0;
                params.path_len = s.mount.directory.size();

                memcpy(params.path, s.mount.directory.data(),
                       s.mount.directory.size());

                status = NtDeviceIoControlFile(vfsctl.get(), 0, nullptr, nullptr,
                                               &iosb, IOCTL_MOXNOX_VFSCTL_UNMOUNT,
                                               &params, (uint32_t)len, nullptr,
                                               0);
                if (!success(status)) {
                    print_stderr("IOCTL_MOXNOX_VFSCTL_UNMOUNT returned {}\n",
                                 status);
                    return false;
                }
            }

            break;
        }
    }

    return true;
}

static bool handle_stop_request(servctl_client& c, span<const uint8_t> buf) {
    unique_handle caller_token;
    nt_status status;

    {
        HANDLE h;
        int len = sizeof(h);

        if (getsockopt(c.fd.get(), SOL_SOCKET, SO_MN_GET_TOKEN, &h, &len))
            return false;

        caller_token.reset(h);
    }

    if (!check_privilege(caller_token.get(), tcb_privilege))
        return false;

    auto& req = *(stop_request*)buf.data();
    auto name = string_view(req.name, buf.size() - offsetof(stop_request, name));

    auto it = services.find(name);

    if (it == services.end())
        return send_no_such_service_reply(c);

    auto& s = it->second;

    if (s.type == service_type::daemon && s.status == service_status::running) {
        PROCESS_BASIC_INFORMATION pbi;
        uint32_t retlen;

        status = NtQueryInformationProcess(s.daemon.proc.get(), PROCESS_INFORMATION_CLASS::BasicInformation,
                                           &pbi, sizeof(pbi), &retlen);
        if (!success(status))
            print_stderr("NtQueryInformationProcess returned {}\n", status);
        else {
            if (pbi.ExitStatus != nt_status::PENDING)
                s.status = service_status::crashed;
        }
    }

    if (s.status != service_status::running)
        return send_service_not_running_reply(c);

    if (!stop_service(s))
        return false;

    s.status = service_status::stopped;

    return send_stop_reply(c);
}

static bool send_service_already_running_reply(servctl_client& c) {
    unique_ptr<uint8_t[]> replybuf;

    replybuf.reset(new uint8_t[sizeof(service_already_running_reply)]);
    if (!replybuf)
        return false;

    auto& reply = *(service_already_running_reply*)replybuf.get();

    reply.type = servctl_type::service_already_running_reply;

    c.out.emplace_back(replybuf, sizeof(service_already_running_reply));

    return true;
}

static bool send_service_failed_reply(servctl_client& c) {
    unique_ptr<uint8_t[]> replybuf;

    replybuf.reset(new uint8_t[sizeof(service_failed_reply)]);
    if (!replybuf)
        return false;

    auto& reply = *(service_failed_reply*)replybuf.get();

    reply.type = servctl_type::service_failed_reply;

    c.out.emplace_back(replybuf, sizeof(service_failed_reply));

    return true;
}

static bool send_start_reply(servctl_client& c) {
    unique_ptr<uint8_t[]> replybuf;

    replybuf.reset(new uint8_t[sizeof(start_reply)]);
    if (!replybuf)
        return false;

    auto& reply = *(start_reply*)replybuf.get();

    reply.type = servctl_type::start_reply;

    c.out.emplace_back(replybuf, sizeof(start_reply));

    return true;
}

static bool handle_start_request(servctl_client& c, span<const uint8_t> buf) {
    unique_handle caller_token;
    nt_status status;

    {
        HANDLE h;
        int len = sizeof(h);

        if (getsockopt(c.fd.get(), SOL_SOCKET, SO_MN_GET_TOKEN, &h, &len))
            return false;

        caller_token.reset(h);
    }

    if (!check_privilege(caller_token.get(), tcb_privilege))
        return false;

    auto& req = *(start_request*)buf.data();
    auto name = string_view(req.name, buf.size() - offsetof(start_request, name));

    auto it = services.find(name);

    if (it == services.end())
        return send_no_such_service_reply(c);

    auto& s = it->second;

    if (s.type == service_type::daemon && s.status == service_status::running) {
        PROCESS_BASIC_INFORMATION pbi;
        uint32_t retlen;

        status = NtQueryInformationProcess(s.daemon.proc.get(), PROCESS_INFORMATION_CLASS::BasicInformation,
                                           &pbi, sizeof(pbi), &retlen);
        if (!success(status))
            print_stderr("NtQueryInformationProcess returned {}\n", status);
        else {
            if (pbi.ExitStatus != nt_status::PENDING)
                s.status = service_status::crashed;
        }
    }

    if (s.status == service_status::running)
        return send_service_already_running_reply(c);

    auto error = [&s]<typename... Args>(type_identity_t<checker<type_identity_t<Args>...>> fmt, Args&&... args) {
        char buf[4096];

        auto sp = span(buf, sizeof(buf));

        sp = format_to(sp, fmt.sv, forward_as_tuple(std::forward<Args>(args)...));

        auto sv = string_view(buf, (size_t)(sp.data() - buf));

        print_stderr("{}\n", sv);
    };

    if (!start_service(s, error)) {
        s.status = service_status::failed;
        return send_service_failed_reply(c);
    }

    s.status = service_status::running;

    return send_start_reply(c);
}

static bool send_add_reply(servctl_client& c) {
    unique_ptr<uint8_t[]> replybuf;

    replybuf.reset(new uint8_t[sizeof(add_reply)]);
    if (!replybuf)
        return false;

    auto& reply = *(add_reply*)replybuf.get();

    reply.type = servctl_type::add_reply;

    c.out.emplace_back(replybuf, sizeof(add_reply));

    return true;
}

static bool check_token_privs(HANDLE token, span<const LUID> sp) {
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

    for (const auto& l : sp) {
        bool found = false;

        for (size_t i = 0; i < privs.PrivilegeCount; i++) {
            if (l == privs.Privileges[i].Luid) {
                found = true;
                break;
            }
        }

        if (!found)
            return false;
    }

    return true;
}

static bool handle_add_request_daemon(servctl_client& c, span<const uint8_t> buf) {
    unique_handle caller_token;

    {
        HANDLE h;
        int len = sizeof(h);

        if (getsockopt(c.fd.get(), SOL_SOCKET, SO_MN_GET_TOKEN, &h, &len))
            return false;

        caller_token.reset(h);
    }

    if (!check_privilege(caller_token.get(), tcb_privilege))
        return false;

    if (buf.size() < offsetof(add_request_daemon, buf))
        return false;

    auto& req = *(add_request_daemon*)buf.data();

    if (buf.size() < offsetof(add_request_daemon, buf) + req.name_len)
        return false;

    if (buf.size() < offsetof(add_request_daemon, buf) + req.name_len + req.command_len)
        return false;

    if (buf.size() < offsetof(add_request_daemon, buf) + req.name_len + req.command_len + req.stdin_len)
        return false;

    if (buf.size() < offsetof(add_request_daemon, buf) + req.name_len + req.command_len + req.stdin_len + req.stdout_len)
        return false;

    if (buf.size() < offsetof(add_request_daemon, buf) + req.name_len + req.command_len + req.stdin_len + req.stdout_len + req.stderr_len)
        return false;

    if (buf.size() < offsetof(add_request_daemon, buf) + req.name_len + req.command_len + req.stdin_len + req.stdout_len + req.stderr_len + (sizeof(LUID) * req.num_privileges))
        return false;

    auto name = string_view(req.buf, req.name_len);
    auto command = string_view(req.buf + req.name_len, req.command_len);
    auto service_stdin = string_view(req.buf + req.name_len + req.command_len,
                                     req.stdin_len);
    auto service_stdout = string_view(req.buf + req.name_len + req.command_len + req.stdin_len,
                                      req.stdout_len);
    auto service_stderr = string_view(req.buf + req.name_len + req.command_len + req.stdin_len + req.stdout_len,
                                      req.stderr_len);
    auto privs = span((LUID*)(req.buf + req.name_len + req.command_len + req.stdin_len + req.stdout_len + req.stderr_len),
                      req.num_privileges);

    if (name.empty() || command.empty())
        return false;

    if (!is_valid_utf8(name))
        return false;

    if (!is_valid_utf8(command))
        return false;

    if (!is_valid_utf8(service_stdin))
        return false;

    if (!is_valid_utf8(service_stdout))
        return false;

    if (!is_valid_utf8(service_stderr))
        return false;

    for (size_t i = 0; i < privs.size(); i++) {
        for (size_t j = i + 1; j < privs.size(); j++) {
            if (privs[i] == privs[j])
                return false;
        }
    }

    if (!check_token_privs(caller_token.get(), privs))
        return false;

    vector<LUID> privsv;

    privsv.assign(privs.begin(), privs.end());

    auto it = services.find(name);

    if (it != services.end())
        return false;

    service serv;

    serv.enabled = req.enabled;
    serv.type = service_type::daemon;
    serv.daemon.command = string{command};
    serv.daemon.privs = privsv;
    serv.daemon.service_stdin = string{service_stdin};
    serv.daemon.service_stdout = string{service_stdout};
    serv.daemon.service_stderr = string{service_stderr};

    services.emplace(name, move(serv));

    // update config_json

    json service_json = {
        {"type", "daemon"},
        {"command", command},
        {"enabled", req.enabled},
    };

    if (!service_stdin.empty())
        service_json["stdin"] = service_stdin;

    if (!service_stdout.empty())
        service_json["stdout"] = service_stdout;

    if (!service_stderr.empty())
        service_json["stderr"] = service_stderr;

    if (!privs.empty()) {
        auto arr = json::array();

        for (const auto& priv : privs) {
            arr.push_back(privilege_to_string_view(priv));
        }

        service_json["privileges"] = arr;
    }

    {
        lock_guard lock(config_lock);

        config_json["services"].emplace(name, service_json);

        if (!flush_config())
            return false;
    }

    return send_add_reply(c);
}

static bool handle_add_request_mount(servctl_client& c, span<const uint8_t> buf) {
    unique_handle caller_token, dir;

    {
        HANDLE h;
        int len = sizeof(h);

        if (getsockopt(c.fd.get(), SOL_SOCKET, SO_MN_GET_TOKEN, &h, &len))
            return false;

        caller_token.reset(h);
    }

    if (!check_privilege(caller_token.get(), tcb_privilege))
        return false;

    if (buf.size() < offsetof(add_request_mount, buf))
        return false;

    auto& req = *(add_request_mount*)buf.data();

    if (buf.size() < offsetof(add_request_mount, buf) + req.name_len)
        return false;

    if (buf.size() < offsetof(add_request_mount, buf) + req.name_len + req.block_device_len)
        return false;

    if (buf.size() < offsetof(add_request_mount, buf) + req.name_len + req.block_device_len + req.directory_len)
        return false;

    if (buf.size() < offsetof(add_request_mount, buf) + req.name_len + req.block_device_len + req.directory_len + req.filesystem_len)
        return false;

    auto name = string_view(req.buf, req.name_len);
    auto block_device = string_view(req.buf + req.name_len, req.block_device_len);
    auto directory = string_view(req.buf + req.name_len + req.block_device_len,
                                 req.directory_len);
    auto filesystem = string_view(req.buf + req.name_len + req.block_device_len + req.directory_len,
                                  req.filesystem_len);

    if (name.empty() || block_device.empty() || directory.empty() || filesystem.empty())
        return false;

    if (!is_valid_utf8(name))
        return false;

    if (!is_valid_utf8(block_device))
        return false;

    if (!is_valid_utf8(directory))
        return false;

    if (!is_valid_utf8(filesystem))
        return false;

    // open directory

    {
        HANDLE h;
        UNICODE_STRING us;
        OBJECT_ATTRIBUTES oa;
        IO_STATUS_BLOCK iosb;
        nt_status status;
        unique_ptr<char16_t[]> buf;

        auto len = utf8_to_utf16_len(directory);

        buf.reset(new char16_t[len]);
        if (!buf)
            return false;

        utf8_to_utf16(span(buf.get(), len), directory);

        memset(&oa, 0, sizeof(oa));
        oa.Length = sizeof(oa);
        oa.ObjectName = &us;

        us.Length = us.MaximumLength = (uint16_t)(len * sizeof(char16_t));
        us.Buffer = buf.get();

        status = NtCreateFile(&h, 0, &oa, &iosb, nullptr, 0, 0, FILE_OPEN,
                              FILE_DIRECTORY_FILE, nullptr, 0);
        if (!success(status))
            return false;

        dir.reset(h);
    }

    // rationalize directory name

    unique_ptr<char[]> directory_buf;

    {
        nt_status status;
        IO_STATUS_BLOCK iosb;
        FILE_NAME_INFORMATION fni;
        unique_ptr<uint8_t[]> buf;

        // get proper name

        status = NtQueryInformationFile(dir.get(), &iosb, &fni, sizeof(fni),
                                        FILE_INFORMATION_CLASS::NameInformation);
        if (!success(status) && status != nt_status::BUFFER_OVERFLOW)
            return false;

        size_t len = offsetof(FILE_NAME_INFORMATION, FileName) + fni.FileNameLength;

        buf.reset(new uint8_t[len]);
        if (!buf)
            return false;

        auto& fni2 = *(FILE_NAME_INFORMATION*)buf.get();

        status = NtQueryInformationFile(dir.get(), &iosb, &fni2, (uint32_t)len,
                                        FILE_INFORMATION_CLASS::NameInformation);
        if (!success(status))
            return false;

        auto u16sv = u16string_view(fni2.FileName, fni2.FileNameLength / sizeof(char16_t));

        auto u8len = utf16_to_utf8_len(u16sv);

        directory_buf.reset(new char[u8len]);
        if (!directory_buf)
            return false;

        utf16_to_utf8(span(directory_buf.get(), u8len), u16sv);

        directory = string_view(directory_buf.get(), u8len);
    }

    auto it = services.find(name);

    if (it != services.end())
        return false;

    service serv;

    serv.enabled = req.enabled;
    serv.type = service_type::mount;
    serv.mount.block_device = string{block_device};
    serv.mount.directory = string{directory};
    serv.mount.filesystem = string{filesystem};

    services.emplace(name, move(serv));

    // update config_json

    json service_json = {
        {"type", "mount"},
        {"block_device", block_device},
        {"directory", directory},
        {"filesystem", filesystem},
        {"enabled", req.enabled},
    };

    {
        lock_guard lock(config_lock);

        config_json["services"].emplace(name, service_json);

        if (!flush_config())
            return false;
    }

    return send_add_reply(c);
}

static bool send_remove_reply(servctl_client& c) {
    unique_ptr<uint8_t[]> replybuf;

    replybuf.reset(new uint8_t[sizeof(remove_reply)]);
    if (!replybuf)
        return false;

    auto& reply = *(remove_reply*)replybuf.get();

    reply.type = servctl_type::remove_reply;

    c.out.emplace_back(replybuf, sizeof(remove_reply));

    return true;
}

static bool handle_remove_request(servctl_client& c, span<const uint8_t> buf) {
    unique_handle caller_token;
    nt_status status;

    {
        HANDLE h;
        int len = sizeof(h);

        if (getsockopt(c.fd.get(), SOL_SOCKET, SO_MN_GET_TOKEN, &h, &len))
            return false;

        caller_token.reset(h);
    }

    if (!check_privilege(caller_token.get(), tcb_privilege))
        return false;

    auto& req = *(remove_request*)buf.data();
    auto name = string_view(req.name, buf.size() - offsetof(remove_request, name));

    auto it = services.find(name);

    if (it == services.end())
        return send_no_such_service_reply(c);

    auto& s = it->second;

    if (s.type == service_type::daemon && s.status == service_status::running) {
        PROCESS_BASIC_INFORMATION pbi;
        uint32_t retlen;

        status = NtQueryInformationProcess(s.daemon.proc.get(), PROCESS_INFORMATION_CLASS::BasicInformation,
                                           &pbi, sizeof(pbi), &retlen);
        if (!success(status))
            print_stderr("NtQueryInformationProcess returned {}\n", status);
        else {
            if (pbi.ExitStatus != nt_status::PENDING)
                s.status = service_status::crashed;
        }
    }

    if (s.status == service_status::running) {
        if (!stop_service(s))
            return false;

        s.status = service_status::stopped;
    }

    services.erase(it);

    {
        lock_guard lock(config_lock);

        config_json["services"].erase(name);

        if (!flush_config())
            return false;
    }

    return send_remove_reply(c);
}

static bool send_enable_reply(servctl_client& c) {
    unique_ptr<uint8_t[]> replybuf;

    replybuf.reset(new uint8_t[sizeof(enable_reply)]);
    if (!replybuf)
        return false;

    auto& reply = *(enable_reply*)replybuf.get();

    reply.type = servctl_type::enable_reply;

    c.out.emplace_back(replybuf, sizeof(enable_reply));

    return true;
}

static bool handle_enable_request(servctl_client& c, span<const uint8_t> buf) {
    unique_handle caller_token;

    {
        HANDLE h;
        int len = sizeof(h);

        if (getsockopt(c.fd.get(), SOL_SOCKET, SO_MN_GET_TOKEN, &h, &len))
            return false;

        caller_token.reset(h);
    }

    if (!check_privilege(caller_token.get(), tcb_privilege))
        return false;

    if (buf.size() < offsetof(enable_request, name))
        return false;

    auto& req = *(enable_request*)buf.data();
    auto name = string_view(req.name, buf.size() - offsetof(enable_request, name));

    auto it = services.find(name);

    if (it == services.end())
        return send_no_such_service_reply(c);

    auto& s = it->second;

    if (!!s.enabled == !!req.enable)
        return send_enable_reply(c);

    s.enabled = !!req.enable;

    {
        lock_guard lock(config_lock);

        config_json["services"][name]["enabled"] = !!req.enable;

        if (!flush_config())
            return false;
    }

    return send_enable_reply(c);
}

static bool handle_halt_request(servctl_client& c, bool reboot) {
    unique_handle caller_token;
    nt_status status;

    {
        HANDLE h;
        int len = sizeof(h);

        if (getsockopt(c.fd.get(), SOL_SOCKET, SO_MN_GET_TOKEN, &h, &len))
            return false;

        caller_token.reset(h);
    }

    if (!check_privilege(caller_token.get(), shutdown_privilege))
        return false;

    // FIXME - once we have dependencies, these should be run in reverse order

    for (auto& [name, s] : services) {
        if (s.type == service_type::daemon && s.status == service_status::running) {
            PROCESS_BASIC_INFORMATION pbi;
            uint32_t retlen;

            status = NtQueryInformationProcess(s.daemon.proc.get(), PROCESS_INFORMATION_CLASS::BasicInformation,
                                               &pbi, sizeof(pbi), &retlen);
            if (!success(status))
                print_stderr("NtQueryInformationProcess returned {}\n", status);
            else {
                if (pbi.ExitStatus != nt_status::PENDING)
                    s.status = service_status::crashed;
            }
        }

        if (s.status == service_status::running) {
            if (s.type == service_type::mount)
                print("Unmounting {}...", s.mount.directory);
            else
                print("Stopping {}...", name);

            if (stop_service(s)) {
                print("\e[9999C\e[8D[ \e[32mokay\e[0m ]\n");
                s.status = service_status::stopped;
            } else
                print("\e[9999C\e[9D[ \e[1;31mfailed\e[0m ]\n");
        }
    }

    status = NtShutdownSystem(reboot ? SHUTDOWN_ACTION::ShutdownReboot : SHUTDOWN_ACTION::ShutdownPowerOff);

    // shouldn't return

    print_stderr("NtShutdownSystem returned {}\n", status);

    return false;
}

static void send_error(servctl_client& c) {
    unique_ptr<uint8_t[]> replybuf;

    replybuf.reset(new uint8_t[sizeof(servctl_msg)]);
    if (!replybuf) {
        print_stderr("new failed\n");
        return;
    }

    auto& msg = *(servctl_msg*)replybuf.get();

    msg.type = servctl_type::error;

    c.out.emplace_back(replybuf, sizeof(servctl_msg));
}

unsigned int services_thread(void*) {
    unique_fd file, sock;
    sockaddr_un name;
    vector<pollfd> pfds;

    if (auto ret = mkdir("/run", 0755); ret == -1) {
        if (*_errno() != EEXIST) {
            print_stderr("mkdir returned {} for /run (errno {})\n", ret,
                         errno_to_string_view(*_errno()));
            NtSetEvent(services_thread_started_event.get(), nullptr);
            return 1;
        }
    }

    if (auto fd = socket(AF_UNIX, SOCK_SEQPACKET, 0); fd < 0) {
        print_stderr("socket returned {} (errno {})\n", fd,
                     errno_to_string_view(*_errno()));
        NtSetEvent(services_thread_started_event.get(), nullptr);
        return 1;
    } else
        sock.reset(fd);

    auto flags = fcntl(sock.get(), F_GETFL);
    if (flags == -1) {
        print_stderr("fcntl returned {} (errno {})\n", flags,
                     errno_to_string_view(*_errno()));
        NtSetEvent(services_thread_started_event.get(), nullptr);
        return 1;
    }

    if (auto ret = fcntl(sock.get(), F_SETFL, flags | O_NONBLOCK); ret == -1) {
        print_stderr("fcntl returned {} (errno {})\n", ret,
                     errno_to_string_view(*_errno()));
        NtSetEvent(services_thread_started_event.get(), nullptr);
        return 1;
    }

    unlink(SERVCTL_SOCKET_PATH);

    name.sun_family = AF_UNIX;
    strcpy(name.sun_path, SERVCTL_SOCKET_PATH);

    if (auto ret = ::bind(sock.get(), (sockaddr*)&name, sizeof(name))) {
        print_stderr("bind returned {} (errno {})\n", ret,
                     errno_to_string_view(*_errno()));
        NtSetEvent(services_thread_started_event.get(), nullptr);
        return 1;
    }

    if (auto ret = listen(sock.get(), 5)) {
        print_stderr("listen returned {} (errno {})\n", ret,
                     errno_to_string_view(*_errno()));
        NtSetEvent(services_thread_started_event.get(), nullptr);
        return 1;
    }

    NtSetEvent(services_thread_started_event.get(), nullptr);

    vector<servctl_client> clients;

    pfds.emplace_back();
    pfds.back().fd = sock.get();
    pfds.back().events = POLLIN;

    while (true) {
        auto ret = poll(pfds.data(), pfds.size(), -1);
        if (ret == -1) {
            print_stderr("poll returned {} (errno {})\n", ret,
                         errno_to_string_view(*_errno()));
            return 1;
        }

        if (pfds[0].revents & POLLIN) {
            auto fd = accept4(sock.get(), nullptr, nullptr, SOCK_NONBLOCK);
            if (fd == -1) {
                print_stderr("accept4 returned {} (errno {})\n", fd,
                             errno_to_string_view(*_errno()));
                continue;
            }

            clients.emplace_back(fd);

            pfds.emplace_back();
            pfds.back().fd = fd;
            pfds.back().events = POLLIN;
        }

        for (size_t i = 1; i < pfds.size(); i++) {
            auto& c = clients[i - 1];

            if (pfds[i].revents & POLLIN) {
                while (true) {
                    uint8_t buf[PAGE_SIZE];

                    auto ret = recv(c.fd.get(), (char*)buf, sizeof(buf), 0);
                    if (ret < 0) {
                        if (*_errno() == EAGAIN)
                            break;

                        print_stderr("recv failed (errno {})\n",
                                     errno_to_string_view(*_errno()));

                        pfds[i].revents |= POLLHUP; // so we drop the FD
                        break;
                    } else if (ret == 0)
                        break;

                    bool okay = false;

                    if ((size_t)ret >= sizeof(servctl_msg)) {
                        auto& msg = *(servctl_msg*)buf;

                        switch (msg.type) {
                            using enum servctl_type;

                            case list_request:
                                okay = handle_list_request(c, span(buf, (size_t)ret));
                                break;

                            case query_request:
                                okay = handle_query_request(c, span(buf, (size_t)ret));
                                break;

                            case stop_request:
                                okay = handle_stop_request(c, span(buf, (size_t)ret));
                                break;

                            case start_request:
                                okay = handle_start_request(c, span(buf, (size_t)ret));
                                break;

                            case add_request_daemon:
                                okay = handle_add_request_daemon(c, span(buf, (size_t)ret));
                                break;

                            case add_request_mount:
                                okay = handle_add_request_mount(c, span(buf, (size_t)ret));
                                break;

                            case remove_request:
                                okay = handle_remove_request(c, span(buf, (size_t)ret));
                                break;

                            case enable_request:
                                okay = handle_enable_request(c, span(buf, (size_t)ret));
                                break;

                            case halt_request:
                                okay = handle_halt_request(c, false);
                                break;

                            case reboot_request:
                                okay = handle_halt_request(c, true);
                                break;

                            default:
                                break;
                        }
                    }

                    if (!okay)
                        send_error(c);
                }

                if (!c.out.empty()) {
                    pfds[i].revents |= POLLOUT; // try to send new messages straightaway
                    pfds[i].events |= POLLOUT;
                }
            }

            if (pfds[i].revents & POLLOUT) {
                while (!c.out.empty()) {
                    if (c.out.front().h) {
                        size_t sent_bytes = 0;
                        iovec vec;
                        nt_status status;
                        IO_STATUS_BLOCK iosb;
                        alignas(MOXNOX_SOCKET_SENDMSG) uint8_t buf[offsetof(MOXNOX_SOCKET_SENDMSG, handles) + sizeof(HANDLE)];

                        auto& p = *(MOXNOX_SOCKET_SENDMSG*)buf;

                        vec.iov_base = c.out.front().data.get();
                        vec.iov_len = c.out.front().len;

                        p.vec = &vec;
                        p.vec_count = 1;
                        p.flags = 0;
                        p.to = nullptr;
                        p.tolen = 0;
                        p.sent_bytes = &sent_bytes;
                        p.num_handles = 1;
                        p.handles[0] = c.out.front().h.get();

                        auto h = _get_osfhandle(c.fd.get());
                        if (h == -1)
                            break;

                        status = NtDeviceIoControlFile((HANDLE)h, 0, nullptr, nullptr, &iosb,
                                                       IOCTL_MOXNOX_SOCKET_SENDMSG, &p,
                                                       (uint32_t)(offsetof(MOXNOX_SOCKET_SENDMSG, handles) + sizeof(HANDLE)),
                                                       nullptr, 0);
                        if (!success(status)) {
                            if (status == nt_status::CANT_WAIT)
                                break;

                            print_stderr("IOCTL_MOXNOX_SOCKET_SENDMSG returned {}\n",
                                        status);

                            pfds[i].revents |= POLLHUP; // so we drop the FD
                            break;
                        }
                    } else {
                        auto ret = send(c.fd.get(), (char*)c.out.front().data.get(),
                                        (int)c.out.front().len, 0);
                        if (ret < 0) {
                            if (*_errno() == EAGAIN)
                                break;

                            print_stderr("send failed (errno {})\n",
                                        errno_to_string_view(*_errno()));

                            pfds[i].revents |= POLLHUP; // so we drop the FD
                            break;
                        }
                    }

                    c.out.pop_front();
                }

                if (c.out.empty())
                    pfds[i].events &= ~POLLOUT;
            }

            if (pfds[i].revents & POLLHUP) {
                pfds.erase(pfds.begin() + i);
                clients.erase(clients.begin() + i - 1);
                break;
            }
        }
    }

    return 0;
}
