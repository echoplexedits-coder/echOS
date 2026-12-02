/* EchOS — user accounts, password hashes and permission checks. */

#ifndef ECHOS_USER_H
#define ECHOS_USER_H

#include <echos/types.h>

#define USER_MAX 16
#define USER_NAME_MAX 32
#define USER_PATH_MAX 64

/* Permission bits, in the traditional rwx order. */
#define USER_READ 4
#define USER_WRITE 2
#define USER_EXEC 1

struct user_info {
    uint32_t uid;
    uint32_t gid;
    uint64_t password_hash; /* 0: no password set */
    char name[USER_NAME_MAX];
    char home[USER_PATH_MAX];
    char shell[USER_PATH_MAX];
};

/* Lookup. */
void user_init(void);
uint32_t user_count(void);
struct user_info *user_find(const char *name);
struct user_info *user_find_uid(uint32_t uid);

/* Account management. user_add() refuses duplicates and invalid names. */
bool user_add(const char *name, uint32_t uid, uint32_t gid);
bool user_remove(const char *name);
bool user_set_password(const char *name, const char *password);

/* Verify a password. A NULL or empty password only matches an account with no
 * password set, so a forgotten empty-hash account cannot be entered blindly. */
bool user_authenticate(const char *name, const char *password);

/* Current identity. user_set_current() refuses unknown UIDs. */
uint32_t user_current_uid(void);
uint32_t user_current_gid(void);
bool user_set_current(uint32_t uid);

/* Permission check with the usual owner/group/other semantics. Root (uid 0)
 * bypasses the check except for execute, which still requires an execute bit. */
bool user_can(uint32_t uid, uint32_t gid, uint32_t file_uid, uint32_t file_gid,
              uint16_t mode, uint8_t want);

/* Hash used for the password database (FNV-1a over a salted name/password). */
uint64_t user_password_hash(const char *name, const char *password);

/* Self-test: accounts, hashes and the permission matrix. */
bool user_self_test(void);

#endif /* ECHOS_USER_H */
