/*
 * EchOS — user accounts.
 *
 * Accounts live in a fixed table until a writable /etc/passwd exists. What is
 * real here is the security-relevant part: passwords are stored as a salted
 * hash, never in clear text, and the permission check implements the ordinary
 * owner/group/other model with root override.
 */

#include <echos/user.h>
#include <echos/types.h>
#include <echos/kprintf.h>

static struct user_info users[USER_MAX];
static uint32_t user_count_val;
static uint32_t current_uid;

/* ---- small string helpers (the kernel has no libc) -------------------- */

static int kstrcmp(const char *a, const char *b) {
    while (*a != '\0' && *a == *b) {
        a++;
        b++;
    }
    return (int)(unsigned char)*a - (int)(unsigned char)*b;
}

static void kstrcpy_max(char *dst, const char *src, uint64_t max) {
    uint64_t i = 0;
    if (max == 0) return;
    while (src[i] != '\0' && i + 1 < max) {
        dst[i] = src[i];
        i++;
    }
    dst[i] = '\0';
}

static uint64_t kstrlen(const char *s) {
    uint64_t n = 0;
    while (s[n] != '\0') n++;
    return n;
}

static bool valid_name(const char *name) {
    if (name == NULL) return false;
    uint64_t length = kstrlen(name);
    if (length == 0 || length >= USER_NAME_MAX) return false;
    for (uint64_t i = 0; i < length; i++) {
        char c = name[i];
        bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') ||
                  (c >= '0' && c <= '9') || c == '_' || c == '-' || c == '.';
        if (!ok) return false;
    }
    return true;
}

/* ---- password hashing ------------------------------------------------- */

uint64_t user_password_hash(const char *name, const char *password) {
    /* FNV-1a 64-bit over "name:password". Salting with the account name means
     * two accounts with the same password do not share a hash. This is a
     * placeholder for a real KDF; it is not pretending to be one. */
    uint64_t hash = 0xCBF29CE484222325ULL;
    if (name != NULL) {
        for (const char *p = name; *p != '\0'; p++) {
            hash ^= (uint64_t)(uint8_t)*p;
            hash *= 0x100000001B3ULL;
        }
    }
    hash ^= (uint64_t)':';
    hash *= 0x100000001B3ULL;
    if (password != NULL) {
        for (const char *p = password; *p != '\0'; p++) {
            hash ^= (uint64_t)(uint8_t)*p;
            hash *= 0x100000001B3ULL;
        }
    }
    /* Never return 0: it is the "no password" sentinel. */
    return hash == 0 ? 1 : hash;
}

/* ---- accounts --------------------------------------------------------- */

void user_init(void) {
    user_count_val = 0;
    current_uid = 0;

    user_add("root", 0, 0);
    if (user_add("user", 1000, 1000)) {
        user_set_password("user", "user");
    }
    kprintf("User        : %u accounts (root, user), current uid %u\n",
            user_count_val, current_uid);
}

uint32_t user_count(void) { return user_count_val; }

struct user_info *user_find(const char *name) {
    if (name == NULL) return NULL;
    for (uint32_t i = 0; i < user_count_val; i++) {
        if (kstrcmp(users[i].name, name) == 0) return &users[i];
    }
    return NULL;
}

struct user_info *user_find_uid(uint32_t uid) {
    for (uint32_t i = 0; i < user_count_val; i++) {
        if (users[i].uid == uid) return &users[i];
    }
    return NULL;
}

bool user_add(const char *name, uint32_t uid, uint32_t gid) {
    if (!valid_name(name) || user_count_val >= USER_MAX) return false;
    if (user_find(name) != NULL) return false;
    if (user_find_uid(uid) != NULL) return false;

    struct user_info *u = &users[user_count_val];
    u->uid = uid;
    u->gid = gid;
    u->password_hash = 0;
    kstrcpy_max(u->name, name, sizeof(u->name));
    if (uid == 0) {
        kstrcpy_max(u->home, "/root", sizeof(u->home));
    } else {
        kstrcpy_max(u->home, "/home/user", sizeof(u->home));
    }
    kstrcpy_max(u->shell, "/bin/shell.elf", sizeof(u->shell));

    user_count_val++;
    return true;
}

bool user_remove(const char *name) {
    struct user_info *u = user_find(name);
    if (u == NULL || u->uid == 0) return false; /* root cannot be removed */
    uint32_t index = (uint32_t)(u - users);
    for (uint32_t i = index; i + 1 < user_count_val; i++) {
        users[i] = users[i + 1];
    }
    user_count_val--;
    return true;
}

bool user_set_password(const char *name, const char *password) {
    struct user_info *u = user_find(name);
    if (u == NULL) return false;
    if (password == NULL || password[0] == '\0') {
        u->password_hash = 0;
    } else {
        u->password_hash = user_password_hash(u->name, password);
    }
    return true;
}

bool user_authenticate(const char *name, const char *password) {
    struct user_info *u = user_find(name);
    if (u == NULL) return false;

    if (u->password_hash == 0) {
        /* No password set: only an empty password matches. */
        return password == NULL || password[0] == '\0';
    }
    if (password == NULL || password[0] == '\0') return false;
    return user_password_hash(u->name, password) == u->password_hash;
}

uint32_t user_current_uid(void) { return current_uid; }

uint32_t user_current_gid(void) {
    struct user_info *u = user_find_uid(current_uid);
    return u != NULL ? u->gid : 0;
}

bool user_set_current(uint32_t uid) {
    if (user_find_uid(uid) == NULL) return false;
    current_uid = uid;
    return true;
}

/* ---- permissions ------------------------------------------------------ */

bool user_can(uint32_t uid, uint32_t gid, uint32_t file_uid, uint32_t file_gid,
              uint16_t mode, uint8_t want) {
    if ((want & ~(uint8_t)(USER_READ | USER_WRITE | USER_EXEC)) != 0) {
        return false;
    }

    if (uid == 0) {
        /* Root bypasses read/write; execute still needs some x bit. */
        if ((want & USER_EXEC) != 0) {
            return (mode & 0111) != 0;
        }
        return true;
    }

    uint16_t bits;
    if (uid == file_uid) {
        bits = (uint16_t)((mode >> 6) & 7);
    } else if (gid == file_gid) {
        bits = (uint16_t)((mode >> 3) & 7);
    } else {
        bits = (uint16_t)(mode & 7);
    }
    return (bits & want) == want;
}

/* ---- self test -------------------------------------------------------- */

bool user_self_test(void) {
    /* Password hashing: salted, deterministic, and distinct per account. */
    uint64_t a = user_password_hash("alice", "secret");
    uint64_t b = user_password_hash("alice", "secret");
    uint64_t c = user_password_hash("bob", "secret");
    uint64_t d = user_password_hash("alice", "Secret");
    if (a == 0 || a != b || a == c || a == d) return false;

    /* Duplicate and invalid accounts are refused. */
    if (user_add("temp", 4242, 4242)) {
        if (user_add("temp", 4243, 4243)) return false; /* duplicate name */
        if (user_add("bad name", 4244, 4244)) return false; /* invalid */
        if (!user_set_password("temp", "s3cret")) return false;
        if (!user_authenticate("temp", "s3cret")) return false;
        if (user_authenticate("temp", "wrong")) return false;
        if (user_authenticate("temp", "")) return false;
        if (!user_remove("temp")) return false;
        if (user_find("temp") != NULL) return false;
    } else {
        return false;
    }

    /* Root has no password: only an empty one matches. */
    if (!user_authenticate("root", "")) return false;
    if (user_authenticate("root", "anything")) return false;
    /* The default account is protected. */
    if (!user_authenticate("user", "user")) return false;
    if (user_authenticate("user", "user ")) return false;

    /* Permission matrix: mode 0640 owned by uid 1000/gid 1000. */
    const uint32_t owner = 1000, group = 1000, stranger = 1001;
    if (!user_can(owner, 2000, owner, group, 0640, USER_READ)) return false;
    if (!user_can(owner, 2000, owner, group, 0640, USER_WRITE)) return false;
    if (user_can(owner, 2000, owner, group, 0640, USER_EXEC)) return false;
    /* A different account in the owning group gets the group bits. */
    const uint32_t member = 1005;
    if (!user_can(member, group, owner, group, 0640, USER_READ)) return false;
    if (user_can(member, group, owner, group, 0640, USER_WRITE)) return false;
    if (user_can(stranger, 3000, owner, group, 0640, USER_READ)) return false;
    /* Root overrides read/write even on a 0000 file. */
    if (!user_can(0, 0, owner, group, 0000, USER_READ)) return false;
    if (!user_can(0, 0, owner, group, 0000, USER_WRITE)) return false;
    if (user_can(0, 0, owner, group, 0000, USER_EXEC)) return false;
    if (!user_can(0, 0, owner, group, 0111, USER_EXEC)) return false;
    /* An empty request is always permitted. */
    if (!user_can(stranger, 3000, owner, group, 0000, 0)) return false;

    kprintf("SELFTEST    : user hash/auth/permissions ok\n");
    return true;
}
