/* EchOS — virtual filesystem: mount table, path lookup, file reads */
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

/*
 * A filesystem implements these three operations. `fs` is the private
 * filesystem object passed to vfs_mount(); `parent` is a directory node.
 */
struct vfs_dirent {
    char name[VFS_NAME_MAX];
    enum vfs_node_type type;
    uint64_t size;   /* bytes, 0 for a directory */
    uint64_t cookie; /* filesystem-private identity */
};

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
};

struct vfs_node {
    char name[VFS_NAME_MAX];
    enum vfs_node_type type;
    uint64_t size;
    uint64_t cookie; /* filesystem-private identity (FAT32: first cluster) */
    void *fs;
    const struct vfs_ops *ops;
};

/* Mount `fs` at `path` ("/" for the root). Filesystems are read-only. */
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

#endif /* ECHOS_VFS_H */
