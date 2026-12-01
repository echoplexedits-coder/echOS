/* EchOS — user management implementation. */

#include <echos/user.h>
#include <echos/types.h>
#include <echos/kprintf.h>

static int kstrcmp(const char *a, const char *b) {
    while (*a && *a == *b) { a++; b++; }
    return (unsigned char)*a - (unsigned char)*b;
}

static void kstrcpy(char *dst, const char *src, uint64_t max) {
    uint64_t i = 0;
    while (src[i] != '\0' && i < max - 1) {
        dst[i] = src[i];
        i++;
    }
    dst[i] = '\0';
}

static struct user_info users[USER_MAX];
static uint32_t user_count_val = 0;
static uint32_t current_uid = 0; /* root */

void user_init(void) {
    user_count_val = 0;
    /* Create root user. */
    user_add("root", 0, 0);
    /* Create default user. */
    user_add("user", 1000, 1000);
    current_uid = 0;
    kprintf("User        : %u users, current uid %u\n", user_count_val, current_uid);
}

uint32_t user_count(void) {
    return user_count_val;
}

struct user_info *user_find(const char *name) {
    if (name == NULL) return NULL;
    for (uint32_t i = 0; i < user_count_val; i++) {
                    if (kstrcmp(users[i].name, name) == 0) {
            return &users[i];
        }
    }
    return NULL;
}

struct user_info *user_find_uid(uint32_t uid) {
    for (uint32_t i = 0; i < user_count_val; i++) {
        if (users[i].uid == uid) {
            return &users[i];
        }
    }
    return NULL;
}

bool user_add(const char *name, uint32_t uid, uint32_t gid) {
    if (name == NULL || user_count_val >= USER_MAX) return false;
    if (user_find(name) != NULL) return false;
    
    struct user_info *u = &users[user_count_val];
    u->uid = uid;
    u->gid = gid;
    /* Copy name. */
    uint32_t i = 0;
    while (name[i] != '\0' && i < USER_NAME_MAX - 1) {
        u->name[i] = name[i];
        i++;
    }
    u->name[i] = '\0';
    
    /* Set home and shell. */
    if (uid == 0) {
        kstrcpy(u->home, "/root", sizeof(u->home));
        kstrcpy(u->shell, "/bin/shell.elf", sizeof(u->shell));
    } else {
        kstrcpy(u->home, "/home/user", sizeof(u->home));
        kstrcpy(u->shell, "/bin/shell.elf", sizeof(u->shell));
    }
    
    user_count_val++;
    return true;
}

bool user_authenticate(const char *name, const char *password) {
    /* Simple authentication: root has no password, user has password "user". */
    struct user_info *u = user_find(name);
    if (u == NULL) return false;
    
    if (u->uid == 0) {
        /* root: no password required */
        return true;
    }
    /* user: password must be "user" */
    if (password != NULL && kstrcmp(password, "user") == 0) {
        return true;
    }
    return false;
}

uint32_t user_current_uid(void) {
    return current_uid;
}

void user_set_current(uint32_t uid) {
    current_uid = uid;
}
