/*
 * EchOS — virtual filesystem.
 *
 * A small mount table plus path resolution. A filesystem supplies root(),
 * lookup(), read(), readdir() and, when it can mutate, write(), truncate(),
 * create(), mkdir(), unlink(), rmdir() and rename(). The VFS turns absolute
 * paths into nodes and into (parent, name) pairs, and owns the generic checks
 * so no filesystem has to repeat them: a path must be absolute, must not end
 * in '/', must not name "." or "..", a component must fit VFS_NAME_MAX, the
 * parent must be a directory, and a filesystem with no mutation operations
 * answers -EROFS instead of being asked.
 *
 * Mounts are matched by longest path prefix, so a future "/mnt/usb" mount can
 * sit above the root filesystem without changing callers.
 */

#include <echos/vfs.h>
#include <echos/abi.h>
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
            return false; /* no parent traversal: it would escape the mount */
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

static bool mutable(const struct vfs_node *node) {
    return node != NULL && node->ops != NULL && node->ops->write != NULL &&
           node->ops->create != NULL && node->ops->unlink != NULL;
}

bool vfs_mutable(const struct vfs_node *node) {
    return mutable(node);
}

int vfs_parent_of(const char *path, struct vfs_node *parent, char *name) {
    if (path == NULL || parent == NULL || name == NULL) {
        return -ECHOS_EINVAL;
    }
    size_t length = string_length(path);
    if (length == 0 || path[0] != '/') {
        return -ECHOS_EINVAL;
    }
    if (path[length - 1] == '/') {
        return -ECHOS_EISDIR; /* a trailing slash names the directory itself */
    }

    size_t slash = 0;
    for (size_t i = 0; i < length; i++) {
        if (path[i] == '/') {
            slash = i;
        }
    }
    const char *base = path + slash + 1;
    size_t base_length = string_length(base);
    if (base_length == 0 || base_length >= VFS_NAME_MAX) {
        return -ECHOS_EINVAL;
    }
    if ((base_length == 1 && base[0] == '.') ||
        (base_length == 2 && base[0] == '.' && base[1] == '.')) {
        return -ECHOS_EINVAL;
    }

    char directory[VFS_NAME_MAX];
    if (slash == 0) {
        directory[0] = '/';
        directory[1] = '\0';
    } else {
        if (slash + 1 > VFS_NAME_MAX) {
            return -ECHOS_EINVAL;
        }
        for (size_t i = 0; i < slash; i++) {
            directory[i] = path[i];
        }
        directory[slash] = '\0';
    }

    if (!vfs_lookup(directory, parent)) {
        return -ECHOS_ENOENT;
    }
    if (parent->type != VFS_NODE_DIRECTORY) {
        return -ECHOS_ENOTDIR;
    }
    for (size_t i = 0; i <= base_length; i++) {
        name[i] = base[i];
    }
    return 0;
}

int vfs_create(const char *path, struct vfs_node *node) {
    struct vfs_node parent;
    char name[VFS_NAME_MAX];
    int status = vfs_parent_of(path, &parent, name);
    if (status < 0) {
        return status;
    }
    if (!mutable(&parent) || parent.ops->create == NULL) {
        return -ECHOS_EROFS;
    }
    return parent.ops->create(parent.fs, &parent, name, node);
}

int vfs_mkdir(const char *path, struct vfs_node *node) {
    struct vfs_node parent;
    char name[VFS_NAME_MAX];
    int status = vfs_parent_of(path, &parent, name);
    if (status < 0) {
        return status;
    }
    if (!mutable(&parent) || parent.ops->mkdir == NULL) {
        return -ECHOS_EROFS;
    }
    return parent.ops->mkdir(parent.fs, &parent, name, node);
}

int vfs_unlink(const char *path) {
    struct vfs_node parent;
    char name[VFS_NAME_MAX];
    int status = vfs_parent_of(path, &parent, name);
    if (status < 0) {
        return status;
    }
    if (!mutable(&parent) || parent.ops->unlink == NULL) {
        return -ECHOS_EROFS;
    }
    return parent.ops->unlink(parent.fs, &parent, name);
}

int vfs_rmdir(const char *path) {
    struct vfs_node parent;
    char name[VFS_NAME_MAX];
    int status = vfs_parent_of(path, &parent, name);
    if (status < 0) {
        return status;
    }
    if (!mutable(&parent) || parent.ops->rmdir == NULL) {
        return -ECHOS_EROFS;
    }
    return parent.ops->rmdir(parent.fs, &parent, name);
}

int vfs_rename(const char *from, const char *to) {
    struct vfs_node old_parent;
    struct vfs_node new_parent;
    char old_name[VFS_NAME_MAX];
    char new_name[VFS_NAME_MAX];

    int status = vfs_parent_of(from, &old_parent, old_name);
    if (status < 0) {
        return status;
    }
    status = vfs_parent_of(to, &new_parent, new_name);
    if (status < 0) {
        return status;
    }
    if (!mutable(&old_parent) || old_parent.ops->rename == NULL) {
        return -ECHOS_EROFS;
    }
    if (old_parent.cookie != new_parent.cookie ||
        old_parent.fs != new_parent.fs) {
        /* Moving an entry between directories needs a copy this filesystem
         * does not have; refusing is honest, guessing is not. */
        return -ECHOS_EXDEV;
    }
    return old_parent.ops->rename(old_parent.fs, &old_parent, old_name,
                                  new_name);
}

int vfs_write(const struct vfs_node *node, uint64_t offset, const void *buffer,
              size_t length, size_t *written) {
    if (node == NULL || written == NULL) {
        return -ECHOS_EINVAL;
    }
    *written = 0;
    if (node->ops == NULL || node->ops->write == NULL) {
        return -ECHOS_EROFS;
    }
    if (node->type != VFS_NODE_FILE) {
        return -ECHOS_EISDIR;
    }
    return node->ops->write(node->fs, (struct vfs_node *)node, offset, buffer,
                            length, written);
}

int vfs_append(struct vfs_node *node, const void *buffer, size_t length,
               size_t *written, uint64_t *position) {
    if (node == NULL || written == NULL || position == NULL) {
        return -ECHOS_EINVAL;
    }
    *written = 0;
    *position = 0;
    if (node->ops == NULL) {
        return -ECHOS_EROFS;
    }
    if (node->type != VFS_NODE_FILE) {
        return -ECHOS_EISDIR;
    }
    if (node->ops->append != NULL) {
        return node->ops->append(node->fs, node, buffer, length, written,
                                 position);
    }
    if (node->ops->write == NULL) {
        return -ECHOS_EROFS;
    }
    /*
     * No atomic append on this filesystem: fall back to its cached size. This
     * is the pre-existing behaviour and is only correct when the caller
     * serialises appenders; every writable filesystem in the tree provides a
     * real append operation, so this path is a compatibility fallback.
     */
    *position = node->size;
    return node->ops->write(node->fs, node, node->size, buffer, length,
                            written);
}

int vfs_sync_all(void) {
    int result = 0;
    for (uint64_t i = 0; i < mount_count; i++) {
        const struct vfs_ops *ops = mounts[i].ops;
        if (ops->sync == NULL) {
            continue;
        }
        int status = ops->sync(mounts[i].fs);
        if (status < 0 && result == 0) {
            result = status;
        }
    }
    return result;
}

int vfs_truncate(struct vfs_node *node, uint64_t size) {
    if (node == NULL) {
        return -ECHOS_EINVAL;
    }
    if (node->ops == NULL || node->ops->truncate == NULL) {
        return -ECHOS_EROFS;
    }
    if (node->type != VFS_NODE_FILE) {
        return -ECHOS_EISDIR;
    }
    return node->ops->truncate(node->fs, node, size);
}
