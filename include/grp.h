// SPDX-License-Identifier: MIT
#pragma once

#include <sys/types.h>

struct group {
    char* gr_name;
    gid_t gr_gid;
    char** gr_mem;
};

#ifdef __cplusplus
extern "C" {
#endif

struct group* getgrgid(gid_t gid);
struct group* getgrnam(const char* name);
int getgrgid_r(gid_t gid, struct group* grp, char* buf, size_t size,
               struct group** result);
int getgrnam_r(const char* name, struct group* grp, char* buf, size_t size,
               struct group** result);
void endgrent(void);
struct group* getgrent(void);
void setgrent(void);
int setgroups(size_t size, const gid_t* list);
int initgroups(const char* user, gid_t group);
int getgrouplist(const char* user, gid_t group, gid_t* groups, int* ngroups);

#ifdef __cplusplus
}
#endif
