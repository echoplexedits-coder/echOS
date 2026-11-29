/*
 * EchOS — virtual filesystem.
 *
 * A small mount table plus path resolution. A filesystem supplies three
 * operations — root(), lookup() and read() — and the VFS turns absolute paths
 * into nodes. Mounts are matched by longest path prefix, so a future
 * "/mnt/usb" mount can sit above the root filesystem without changing
 * callers. Everything is read-only for now.
 */

#include <echos/vfs.h>
#include <echos/types.h>

struct vfs_mount_point {
    char path[VFS_NAME_MAX];
    void *fs;
    const struct vfs_ops *ops;
};

static struct vfs_mount_point mounts[VFS_MAX_MOUNTS];
static uint64_t mount_count;

static size_t string_length(const char *text) {
    size_t length = 0;
    while (text[length] != '\0') {
        length++;
    }
    return length;
}

static bool string_equal(const char *left, const char *right) {
    while (*left != '\0' && *right != '\0') {
        if (*left != *right) {
            return false;
        }
        left++;
        right++;
    }
    return *left == '\0' && *right == '\0';
}

bool vfs_mount(const char *path, void *fs, const struct vfs_ops *ops) {
    if (path == NULL || fs == NULL || ops == NULL || ops->root == NULL ||
        ops->lookup == NULL || ops->read == NULL) {
        return false;
    }
    if (mount_count >= VFS_MAX_MOUNTS) {
        return false;
    }

    size_t length = string_length(path);
    if (length == 0 || length >= VFS_NAME_MAX || path[0] != '/') {
        return false;
    }

    for (uint64_t i = 0; i < mount_count; i++) {
        if (string_equal(mounts[i].path, path)) {
            return false; /* a mount point may only be used once */
        }
    }

    struct vfs_mount_point *mount = &mounts[mount_count++];
    for (size_t i = 0; i <= length; i++) {
        mount->path[i] = path[i];
    }
    mount->fs = fs;
    mount->ops = ops;
    return true;
}

/* Longest path-prefix match; returns the part of `path` below the mount. */
static const struct vfs_mount_point *find_mount(const char *path,
                                               const char **remainder) {
    const struct vfs_mount_point *best = NULL;
    size_t best_length = 0;

    for (uint64_t i = 0; i < mount_count; i++) {
        struct vfs_mount_point *mount = &mounts[i];
        size_t length = string_length(mount->path);

        if (length == 1) { /* "/" */
            if (length > best_length) {
                best = mount;
                best_length = length;
            }
            continue;
        }
        if (length <= best_length) {
            continue;
        }
        bool prefix = true;
        for (size_t c = 0; c < length; c++) {
            if (path[c] != mount->path[c]) {
                prefix = false;
                break;
            }
        }
        if (!prefix) {
            continue;
        }
        if (path[length] != '/' && path[length] != '\0') {
            continue;
        }
        best = mount;
        best_length = length;
    }

    if (best == NULL) {
        return NULL;
    }
    const char *rest = path + (best_length == 1 ? 1 : best_length);
    while (*rest == '/') {
        rest++;
    }
    *remainder = rest;
    return best;
}

bool vfs_lookup(const char *path, struct vfs_node *node) {
    if (path == NULL || node == NULL || path[0] != '/') {
        return false;
    }

    const char *rest = NULL;
    const struct vfs_mount_point *mount = find_mount(path, &rest);
    if (mount == NULL) {
        return false;
    }

    struct vfs_node current;
    if (!mount->ops->root(mount->fs, &current)) {
        return false;
    }

    while (*rest != '\0') {
        if (current.type != VFS_NODE_DIRECTORY) {
            return false;
        }

        char component[VFS_NAME_MAX];
        size_t length = 0;
        while (*rest != '\0' && *rest != '/') {
            if (length + 1 >= VFS_NAME_MAX) {
                return false;
            }
            component[length++] = *rest++;
        }
        component[length] = '\0';
        while (*rest == '/') {
            rest++;
        }
        if (length == 0) {
            continue;
        }
        if (component[0] == '.' && component[1] == '\0') {
            continue; /* current directory */
        }
        if (component[0] == '.' && component[1] == '.' && component[2] == '\0') {
            return false; /* no parent traversal in a read-only VFS */
        }

        struct vfs_node next;
        if (!mount->ops->lookup(mount->fs, &current, component, &next)) {
            return false;
        }
        current = next;
    }

    *node = current;
    return true;
}

bool vfs_read(const struct vfs_node *node, uint64_t offset, void *buffer,
              size_t length, size_t *bytes_read) {
    if (node == NULL || node->ops == NULL || node->ops->read == NULL ||
        bytes_read == NULL) {
        return false;
    }
    *bytes_read = 0;
    if (node->type != VFS_NODE_FILE || offset >= node->size) {
        return offset >= node->size;
    }

    uint64_t available = node->size - offset;
    if (length > available) {
        length = (size_t)available;
    }
    return node->ops->read(node->fs, node, offset, buffer, length, bytes_read);
}

bool vfs_readdir(const struct vfs_node *directory, uint64_t index,
                 struct vfs_dirent *entry) {
    if (directory == NULL || entry == NULL) {
        return false;
    }
    if (directory->type != VFS_NODE_DIRECTORY || directory->ops == NULL ||
        directory->ops->readdir == NULL) {
        return false;
    }
    return directory->ops->readdir(directory->fs, directory, index, entry);
}

int64_t vfs_read_file(const char *path, void *buffer, size_t max_length) {
    struct vfs_node node;
    if (!vfs_lookup(path, &node) || node.type != VFS_NODE_FILE) {
        return -1;
    }
    if (node.size > max_length) {
        return -1;
    }

    size_t bytes_read = 0;
    if (!vfs_read(&node, 0, buffer, (size_t)node.size, &bytes_read)) {
        return -1;
    }
    return (int64_t)bytes_read;
}
