/* EchOS — user management. */

#ifndef ECHOS_USER_H
#define ECHOS_USER_H

#include <echos/types.h>

#define USER_MAX 16
#define USER_NAME_MAX 32
#define USER_PASS_MAX 64

struct user_info {
    uint32_t uid;
    uint32_t gid;
    char name[USER_NAME_MAX];
    char home[64];
    char shell[64];
};

/* User management API. */
void user_init(void);
uint32_t user_count(void);
struct user_info *user_find(const char *name);
struct user_info *user_find_uid(uint32_t uid);
bool user_add(const char *name, uint32_t uid, uint32_t gid);
bool user_authenticate(const char *name, const char *password);
uint32_t user_current_uid(void);
void user_set_current(uint32_t uid);

#endif /* ECHOS_USER_H */
