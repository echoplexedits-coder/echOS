/* EchOS — virtual filesystem: mount table, path lookup, files and directories */
#ifndef ECHOS_VFS_H
#define ECHOS_VFS_H

#include <echos/types.h>

#define VFS_NAME_MAX 64
#define VFS_MAX_MOUNTS 4

enum vfs_node_type {
    VFS_NODE_FILE,
    VFS_NODE_DIRECTORY,
};

struct vfs_node;

struct vfs_dirent {
    char name[VFS_NAME_MAX];
    enum vfs_node_type type;
    uint64_t size;   /* bytes, 0 for a directory */
    uint64_t cookie; /* filesystem-private identity */
};

/*
 * A filesystem implements the operations below. `fs` is the private filesystem
 * object passed to vfs_mount(); `parent` is a directory node.
 *
 * Read operations return bool, as they always have: false is "no" or "failed".
 * Mutation operations return 0 or a negative errno, because creating, deleting
 * and renaming have distinguishable failures (EEXIST, ENOTEMPTY, EISDIR, ...)
 * that a boolean would flatten into one. A read-only filesystem simply leaves
 * the mutation pointers NULL, and the VFS answers -EROFS without asking it.
 *
 * Mutating calls take `struct vfs_node *` (not const) for the target file,
 * because they update the node's size as well as the directory entry: an open
 * descriptor's cached size has to follow the file it names.
 */
struct vfs_ops {
    bool (*root)(void *fs, struct vfs_node *node);
    bool (*lookup)(void *fs, const struct vfs_node *parent, const char *name,
                   struct vfs_node *node);
    bool (*read)(void *fs, const struct vfs_node *node, uint64_t offset,
                 void *buffer, size_t length, size_t *bytes_read);
    /*
     * Directory enumeration by index. Returns true and fills `entry` for a
     * valid index, false for end of directory or an error. "." and ".." are
     * not reported; a directory is enumerated in on-disk order.
     */
    bool (*readdir)(void *fs, const struct vfs_node *directory, uint64_t index,
                    struct vfs_dirent *entry);

    /* 0 or -errno. `written` is set to the bytes stored, which is `length`
     * unless the filesystem ran out of space partway. */
    int (*write)(void *fs, struct vfs_node *node, uint64_t offset,
                 const void *buffer, size_t length, size_t *written);
    /*
     * Atomic append: pick the position from the filesystem's authoritative
     * size and store the bytes as one logical operation, so two O_APPEND
     * descriptors opened before either wrote cannot choose the same offset.
     * `position` receives the offset the bytes landed at. Optional; when NULL,
     * vfs_append() falls back to writing at node->size.
     */
    int (*append)(void *fs, struct vfs_node *node, const void *buffer,
                  size_t length, size_t *written, uint64_t *position);
    /* Change the size: free clusters above it, zero-fill when it grows. */
    int (*truncate)(void *fs, struct vfs_node *node, uint64_t size);
    /* Create a file (attributes 0x20) in `parent` and return its node. */
    int (*create)(void *fs, const struct vfs_node *parent, const char *name,
                  struct vfs_node *node);
    /* Create a directory with "." and ".." already in it. */
    int (*mkdir)(void *fs, const struct vfs_node *parent, const char *name,
                 struct vfs_node *node);
    /* Remove a file, releasing its cluster chain exactly once. */
    int (*unlink)(void *fs, const struct vfs_node *parent, const char *name);
    /* Remove an empty directory; a non-empty one is -ENOTEMPTY. */
    int (*rmdir)(void *fs, const struct vfs_node *parent, const char *name);
    /* Rename within one directory; the only rename this filesystem offers. */
    int (*rename)(void *fs, const struct vfs_node *parent, const char *from,
                  const char *to);
    /* Push cached state to the device. Optional. */
    int (*sync)(void *fs);
};

struct vfs_node {
    char name[VFS_NAME_MAX];
    enum vfs_node_type type;
    uint64_t size;
    uint64_t cookie; /* filesystem-private identity (FAT32: first cluster) */
    uint64_t parent; /* filesystem-private parent identity (FAT32: cluster) */
    void *fs;
    const struct vfs_ops *ops;
};

/* Mount `fs` at `path` ("/" for the root). */
bool vfs_mount(const char *path, void *fs, const struct vfs_ops *ops);

/* Resolve an absolute path through the mount table and filesystem lookup. */
bool vfs_lookup(const char *path, struct vfs_node *node);

bool vfs_read(const struct vfs_node *node, uint64_t offset, void *buffer,
              size_t length, size_t *bytes_read);

/*
 * The `index`-th entry of a directory (0-based). Returns false at the end of
 * the directory, for a non-directory node, or when the filesystem has no
 * enumeration operation.
 */
bool vfs_readdir(const struct vfs_node *directory, uint64_t index,
                 struct vfs_dirent *entry);

/* Convenience: read a whole file into `buffer`; returns bytes read or -1. */
int64_t vfs_read_file(const char *path, void *buffer, size_t max_length);

/* ------------------------------------------------------------------------- */
/* Path splitting and mutation                                               */
/* ------------------------------------------------------------------------- */

/*
 * Split `/dir/name` into the directory node and the final component. Returns 0
 * or a negative errno. `name` must have room for VFS_NAME_MAX bytes. A path
 * that ends in '/' is a directory reference and is refused here: every caller
 * of these functions names something to create, remove or rename.
 */
int vfs_parent_of(const char *path, struct vfs_node *parent, char *name);

/* 0 or -errno. -EROFS when the filesystem cannot mutate. */
int vfs_create(const char *path, struct vfs_node *node);
int vfs_mkdir(const char *path, struct vfs_node *node);
int vfs_unlink(const char *path);
int vfs_rmdir(const char *path);
int vfs_rename(const char *from, const char *to);

/* 0 or -errno. `written` receives the number of bytes stored. */
int vfs_write(const struct vfs_node *node, uint64_t offset, const void *buffer,
              size_t length, size_t *written);
/*
 * Append through the filesystem's atomic append operation when it has one.
 * `position` receives the offset the bytes were stored at. A filesystem with
 * no append operation falls back to node->size, which is only safe when the
 * caller serialises appenders itself.
 */
int vfs_append(struct vfs_node *node, const void *buffer, size_t length,
               size_t *written, uint64_t *position);
int vfs_truncate(struct vfs_node *node, uint64_t size);

/* True when the node's filesystem offers mutation at all. */
bool vfs_mutable(const struct vfs_node *node);

/* Flush every mounted filesystem that has a sync operation. 0 or -errno. */
int vfs_sync_all(void);

#endif /* ECHOS_VFS_H */
