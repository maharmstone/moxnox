// SPDX-License-Identifier: GPL-2.0-only
#include <algorithm>
#include <span>
#include <string_view>
#include <memory>
#include <stdlib.h>
#include <stdint.h>
#include <string.h>

import nt;
import ntdll;
import unique_handle;
import print;
import list;

using namespace std;

struct ps_entry {
    list_entry le;
    uintptr_t pid;
    unique_ptr<char16_t[]> image_path;
    u16string_view image_path_sv;
};

static void get_process_name(ps_entry& e, HANDLE proc) {
    nt_status status;
    UNICODE_STRING us;
    uint32_t retlen;
    unique_ptr<uint8_t[]> buffer;

    status = NtQueryInformationProcess(proc, PROCESS_INFORMATION_CLASS::ImageFileName,
                                       &us, sizeof(us), &retlen);
    if (!success(status) && status != nt_status::INFO_LENGTH_MISMATCH) {
        print_stderr("NtQueryInformationProcess returned {}\n", status);
        return;
    }

    buffer.reset(new uint8_t[retlen]);
    if (!buffer) {
        print_stderr("new failed\n");
        return;
    }

    status = NtQueryInformationProcess(proc, PROCESS_INFORMATION_CLASS::ImageFileName,
                                       buffer.get(), retlen, &retlen);
    if (!success(status)) {
        print_stderr("NtQueryInformationProcess returned {}\n", status);
        return;
    }

    auto& us2 = *(UNICODE_STRING*)buffer.get();

    e.image_path.reset(new char16_t[us2.Length / sizeof(char16_t)]);
    if (!e.image_path) {
        print_stderr("new failed\n");
        return;
    }

    memcpy(e.image_path.get(), us2.Buffer, us2.Length);

    e.image_path_sv = u16string_view(e.image_path.get(), us2.Length / sizeof(char16_t));
}

int main() {
    PROCESS_BASIC_INFORMATION pbi;
    unique_handle proc;
    HANDLE h;
    list_entry list = { &list, &list };
    unsigned int num_entries = 0;

    while (true) {
        auto status = NtGetNextProcess(proc.get(), PROCESS_QUERY_LIMITED_INFORMATION,
                                       0, 0, &h);
        if (status == nt_status::NO_MORE_ENTRIES)
            break;
        else if (!success(status)) {
            print_stderr("NtGetNextProcess returned {}\n", status);
            return 1;
        }

        proc.reset(h);

        status = NtQueryInformationProcess(proc.get(),
                                           PROCESS_INFORMATION_CLASS::BasicInformation,
                                           &pbi, sizeof(pbi), nullptr);
        if (!success(status)) {
            print_stderr("NtQueryInformationProcess returned {}\n", status);
            return 1;
        }

        auto e = new ps_entry;
        if (!e) {
            print_stderr("new failed\n");
            return 1;
        }

        e->pid = pbi.UniqueProcessId;

        get_process_name(*e, proc.get());

        insert_tail_list(list, e->le);
        num_entries++;
    }

    // sort list by PID

    auto arr = (ps_entry**)malloc(sizeof(ps_entry*) * num_entries);
    if (!arr)
        return 1;

    {
        auto ptr = arr;

        for (auto le = list.next; le != &list; le = le->next) {
            auto& ent = containing_record<ps_entry>(le);

            *ptr = &ent;
            ptr++;
        }
    }

    ranges::sort(span(arr, num_entries), [](ps_entry* a, ps_entry* b) -> bool {
        return a->pid < b->pid;
    });

    unsigned int pid_length = 5;

    if (num_entries > 0) {
        auto& e = containing_record<ps_entry>(list.prev);
        auto pid = e.pid;
        unsigned int sf = 0;

        while (pid > 0) {
            sf++;
            pid /= 10;
        }

        pid_length = max(pid_length, sf);
    }

    for (unsigned int i = 3; i < pid_length; i++) {
        print(" ");
    }

    print("PID");
    // FIXME - TTY
    // FIXME - TIME
    print(" CMD\n");

    // FIXME - all the other format specifiers

    for (unsigned int i = 0; i < num_entries; i++) {
        auto& e = *arr[i];

        print("{:{}} ", e.pid, pid_length);

        if (!e.image_path_sv.empty()) {
            auto sv = e.image_path_sv;

            if (auto bs = sv.find_last_of(u'/'); bs != u16string_view::npos)
                sv = u16string_view(sv.data() + bs + 1, sv.size() - bs - 1);

            if (auto dot = sv.find_last_of(u'.'); dot != u16string_view::npos)
                sv = u16string_view(sv.data(), dot);

            print("{}", sv);
        }

        print("\n");

        remove_entry_list(e.le);
        delete &e;
    }

    return 0;
}
