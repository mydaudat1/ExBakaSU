#include <asm/ioctls.h>
#include <linux/cred.h>
#include <linux/errno.h>
#include <linux/fcntl.h>
#include <linux/fs.h>
#include <linux/kernel.h>
#include <linux/kdev_t.h>
#include <linux/mm.h>
#include <linux/mman.h>
#include <linux/mutex.h>
#include <linux/ratelimit.h>
#include <linux/rcupdate.h>
#include <linux/sched.h>
#include <linux/slab.h>
#include <linux/static_key.h>
#include <linux/string.h>
#include <linux/types.h>
#include <linux/version.h>

#include "compat/kernel_compat.h"
#include "feature/protect_partitions.h"
#include "policy/feature.h"
#include "uapi/supercall.h"

#include "klog.h" // IWYU pragma: keep

#if LINUX_VERSION_CODE >= KERNEL_VERSION(5, 10, 0)
#include "hook/lsm_hook_magic.h"
#endif

/*
 * Protect selected partitions.
 *
 * The selected set is arbitrary: any block-device partition (or whole
 * disk) userspace picks, system or not. While the feature is enabled,
 * raw writes to a selected device are refused with -EROFS in the LSM
 * hooks below, no matter the caller's uid or capabilities:
 *
 *   - file_open:        open(O_WRONLY/O_RDWR/O_TRUNC) of the device node
 *   - inode_permission: MAY_WRITE checks (open, truncate, access(W_OK))
 *   - file_permission:  write()/pwrite()/splice/... through a fd that was
 *                       already open for writing before enabling
 *   - mmap_file /
 *     file_mprotect:    establishing a writable mapping
 *   - file_ioctl:       mutating ioctls (BLKDISCARD, BLKZEROOUT, BLKPG,
 *                       passthrough commands, ...); only a small
 *                       read-only query allowlist passes
 *
 * A write to the parent whole-disk device of a selected partition is
 * refused as well, because it would overwrite the partition. Selecting
 * a whole disk protects the disk node itself; ksud expands a whole-disk
 * selection to the disk plus all of its partitions before pushing the
 * list here, so writes through the partition nodes are refused too.
 *
 * Deliberately out of scope: writes through a filesystem mounted on the
 * partition (protecting e.g. userdata must not break the running
 * system; mount it read-only for that), kernel-internal writers
 * (filesystems, dm/loop stacked on top, swap, firmware drivers), and
 * writable mappings established before the feature was enabled. The
 * feature can be toggled and the list replaced at any time through the
 * supercall, which is also how protection is lifted for flashing/OTA.
 */

#ifdef KSU_COMPAT_USE_STATIC_KEY
static DEFINE_STATIC_KEY_FALSE(ksu_protect_partitions_enabled);
#else
static bool ksu_protect_partitions_enabled __read_mostly = false;
#endif

struct ksu_protected_entry {
    dev_t dev;
    /* Whole-disk device containing @dev, == @dev for a whole disk. */
    dev_t disk_dev;
    char name[KSU_PROTECTED_PARTITION_NAME_LEN];
};

struct ksu_protected_list {
    struct rcu_head rcu;
    u32 count;
    struct ksu_protected_entry entries[];
};

static struct ksu_protected_list __rcu *ksu_protected_list;
static DEFINE_MUTEX(ksu_protected_list_lock);

static bool protect_partitions_enabled(void)
{
#ifdef KSU_COMPAT_USE_STATIC_KEY
    return static_branch_unlikely(&ksu_protect_partitions_enabled);
#else
    return ksu_protect_partitions_enabled;
#endif
}

// Returns -EROFS when @inode is a selected block device (or the parent
// disk of one) and protection is enabled, 0 otherwise.
static int protect_partitions_check_inode(struct inode *inode, const char *what)
{
    struct ksu_protected_list *list;
    dev_t dev;
    u32 i;
    char name[KSU_PROTECTED_PARTITION_NAME_LEN];

    if (!protect_partitions_enabled())
        return 0;
    if (!inode || !S_ISBLK(inode->i_mode))
        return 0;

    dev = inode->i_rdev;
    name[0] = '\0';

    rcu_read_lock();
    list = rcu_dereference(ksu_protected_list);
    if (list) {
        for (i = 0; i < list->count; i++) {
            if (dev == list->entries[i].dev || dev == list->entries[i].disk_dev) {
                strscpy(name, list->entries[i].name, sizeof(name));
                break;
            }
        }
    }
    rcu_read_unlock();

    if (!name[0])
        return 0;

    pr_warn_ratelimited("protect_partitions: blocked %s to %s (%u:%u) by %s (pid %d, uid %u)\n", what, name, MAJOR(dev),
                        MINOR(dev), current->comm, current->pid, ksu_get_uid_t(current_uid()));
    return -EROFS;
}

/*
 * On kernel >= 5.10 the handlers replace the SELinux LSM slot, so they
 * must chain to the original SELinux handler themselves (first, so its
 * denials and audit records keep precedence). On older kernels they are
 * plain LSM list entries and the framework chains for us.
 */
#if LINUX_VERSION_CODE >= KERNEL_VERSION(5, 10, 0)
typedef int (*ksu_file_open_fn)(struct file *file);
typedef int (*ksu_inode_permission_fn)(struct inode *inode, int mask);
typedef int (*ksu_file_permission_fn)(struct file *file, int mask);
typedef int (*ksu_mmap_file_fn)(struct file *file, unsigned long reqprot, unsigned long prot, unsigned long flags);
typedef int (*ksu_file_mprotect_fn)(struct vm_area_struct *vma, unsigned long reqprot, unsigned long prot);
typedef int (*ksu_file_ioctl_fn)(struct file *file, unsigned int cmd, unsigned long arg);

static struct ksu_lsm_hook protect_partitions_hooks[];
#endif

int __nocfi ksu_protect_partitions_file_open(struct file *file)
{
#if LINUX_VERSION_CODE >= KERNEL_VERSION(5, 10, 0)
    ksu_file_open_fn orig = (ksu_file_open_fn)protect_partitions_hooks[0].original;
    int ret = orig ? orig(file) : 0;

    if (ret)
        return ret;
#endif
    if (!(file->f_mode & FMODE_WRITE) && !(file->f_flags & O_TRUNC))
        return 0;
    return protect_partitions_check_inode(file_inode(file), "open for write");
}

int __nocfi ksu_protect_partitions_inode_permission(struct inode *inode, int mask)
{
#if LINUX_VERSION_CODE >= KERNEL_VERSION(5, 10, 0)
    ksu_inode_permission_fn orig = (ksu_inode_permission_fn)protect_partitions_hooks[1].original;
    int ret = orig ? orig(inode, mask) : 0;

    if (ret)
        return ret;
#endif
    if (!(mask & MAY_WRITE))
        return 0;
    return protect_partitions_check_inode(inode, "write permission");
}

int __nocfi ksu_protect_partitions_file_permission(struct file *file, int mask)
{
#if LINUX_VERSION_CODE >= KERNEL_VERSION(5, 10, 0)
    ksu_file_permission_fn orig = (ksu_file_permission_fn)protect_partitions_hooks[2].original;
    int ret = orig ? orig(file, mask) : 0;

    if (ret)
        return ret;
#endif
    if (!(mask & MAY_WRITE))
        return 0;
    return protect_partitions_check_inode(file_inode(file), "write");
}

int __nocfi ksu_protect_partitions_mmap_file(struct file *file, unsigned long reqprot, unsigned long prot,
                                             unsigned long flags)
{
#if LINUX_VERSION_CODE >= KERNEL_VERSION(5, 10, 0)
    ksu_mmap_file_fn orig = (ksu_mmap_file_fn)protect_partitions_hooks[3].original;
    int ret = orig ? orig(file, reqprot, prot, flags) : 0;

    if (ret)
        return ret;
#endif
    if (!file || !(prot & PROT_WRITE))
        return 0;
    return protect_partitions_check_inode(file_inode(file), "writable mmap");
}

int __nocfi ksu_protect_partitions_file_mprotect(struct vm_area_struct *vma, unsigned long reqprot, unsigned long prot)
{
#if LINUX_VERSION_CODE >= KERNEL_VERSION(5, 10, 0)
    ksu_file_mprotect_fn orig = (ksu_file_mprotect_fn)protect_partitions_hooks[4].original;
    int ret = orig ? orig(vma, reqprot, prot) : 0;

    if (ret)
        return ret;
#endif
    if (!vma->vm_file || !(prot & PROT_WRITE))
        return 0;
    return protect_partitions_check_inode(file_inode(vma->vm_file), "writable mprotect");
}

// Read-only query ioctls that stay allowed on a protected partition.
// Everything else (discard, zeroout, partition-table edits, zone
// management, SCSI/NVMe/MMC passthrough, ...) is refused, including
// commands this kernel does not know about yet.
static bool protect_partitions_ioctl_is_readonly(unsigned int cmd)
{
    switch (cmd) {
    case FIOCLEX:
    case FIONCLEX:
    case FIONREAD:
    case FIOASYNC:
    case FIGETBSZ:
#ifdef FS_IOC_GETFLAGS
    case FS_IOC_GETFLAGS:
#endif
    case BLKROGET:
    case BLKGETSIZE:
    case BLKGETSIZE64:
    case BLKSSZGET:
    case BLKBSZGET:
    case BLKPBSZGET:
    case BLKIOMIN:
    case BLKIOOPT:
    case BLKALIGNOFF:
    case BLKDISCARDZEROES:
    case BLKRAGET:
    case BLKSECTGET:
#ifdef BLKGETZONESZ
    case BLKGETZONESZ:
#endif
#ifdef BLKREPORTZONE
    case BLKREPORTZONE:
#endif
#ifdef BLKGETDISKSEQ
    case BLKGETDISKSEQ:
#endif
#ifdef BLKGETNRZONES
    case BLKGETNRZONES:
#endif
        return true;
    default:
        return false;
    }
}

int __nocfi ksu_protect_partitions_file_ioctl(struct file *file, unsigned int cmd, unsigned long arg)
{
#if LINUX_VERSION_CODE >= KERNEL_VERSION(5, 10, 0)
    ksu_file_ioctl_fn orig = (ksu_file_ioctl_fn)protect_partitions_hooks[5].original;
    int ret = orig ? orig(file, cmd, arg) : 0;

    if (ret)
        return ret;
#endif
    if (protect_partitions_ioctl_is_readonly(cmd))
        return 0;
    return protect_partitions_check_inode(file_inode(file), "mutating ioctl");
}

#if LINUX_VERSION_CODE >= KERNEL_VERSION(5, 10, 0)
static struct ksu_lsm_hook protect_partitions_hooks[] = {
    KSU_LSM_HOOK_INIT(file_open, "selinux_file_open", ksu_protect_partitions_file_open, 0),
    KSU_LSM_HOOK_INIT(inode_permission, "selinux_inode_permission", ksu_protect_partitions_inode_permission, 0),
    KSU_LSM_HOOK_INIT(file_permission, "selinux_file_permission", ksu_protect_partitions_file_permission, 0),
    KSU_LSM_HOOK_INIT(mmap_file, "selinux_mmap_file", ksu_protect_partitions_mmap_file, 0),
    KSU_LSM_HOOK_INIT(file_mprotect, "selinux_file_mprotect", ksu_protect_partitions_file_mprotect, 0),
    KSU_LSM_HOOK_INIT(file_ioctl, "selinux_file_ioctl", ksu_protect_partitions_file_ioctl, 0),
};

static DEFINE_MUTEX(protect_partitions_hook_lock);
static bool protect_partitions_hooks_installed;

// Hooks are installed lazily on first enable, so a kernel that never
// uses the feature never gets its LSM slots patched. They stay
// installed after disabling (the enabled check is a static key) to
// avoid unhook races on every toggle.
static int protect_partitions_install_hooks(void)
{
    int ret = 0;
    size_t i;

    mutex_lock(&protect_partitions_hook_lock);
    if (protect_partitions_hooks_installed)
        goto out;

    for (i = 0; i < ARRAY_SIZE(protect_partitions_hooks); i++) {
        ret = ksu_lsm_hook(&protect_partitions_hooks[i]);
        if (ret) {
            pr_err("protect_partitions: failed to hook %s: %d\n", protect_partitions_hooks[i].head_name, ret);
            while (i-- > 0)
                ksu_lsm_unhook(&protect_partitions_hooks[i]);
            goto out;
        }
    }
    protect_partitions_hooks_installed = true;
    pr_info("protect_partitions: LSM hooks installed\n");
out:
    mutex_unlock(&protect_partitions_hook_lock);
    return ret;
}

static void protect_partitions_remove_hooks(void)
{
    size_t i;

    mutex_lock(&protect_partitions_hook_lock);
    if (protect_partitions_hooks_installed) {
        for (i = ARRAY_SIZE(protect_partitions_hooks); i-- > 0;)
            ksu_lsm_unhook(&protect_partitions_hooks[i]);
        protect_partitions_hooks_installed = false;
    }
    mutex_unlock(&protect_partitions_hook_lock);
}
#endif // kernel >= 5.10

/*
 * The parent whole-disk device is supplied by userspace (ksud resolves
 * it through sysfs). The kernel deliberately does not look the device
 * up itself: the gendisk lookup APIs (get_gendisk, bdget) were removed
 * from recent kernels and are not in the GKI KMI whitelist, and the
 * caller is already manager/root. A stale device number therefore
 * fails safe: it can only ever block writes, never allow them.
 */
static int protect_partitions_disk_dev(const struct ksu_protected_partition *entry, dev_t dev, dev_t *disk_dev)
{
    *disk_dev = dev;
    if (!entry->disk_major)
        return 0;
    // A partition always shares its parent disk's major.
    if (entry->disk_major != entry->major)
        return -EINVAL;
    *disk_dev = MKDEV(entry->disk_major, entry->disk_minor);
    return 0;
}

static bool protect_partitions_name_valid(const char *name)
{
    size_t i;

    for (i = 0; i < KSU_PROTECTED_PARTITION_NAME_LEN; i++) {
        unsigned char c = name[i];

        if (!c)
            return true;
        // The name is only a label, but it ends up in the kernel log.
        if (c < 0x20 || c == 0x7f)
            return false;
    }
    return false; // not NUL-terminated
}

int ksu_protect_partitions_set(const struct ksu_protected_partition *entries, u32 count)
{
    struct ksu_protected_list *new_list = NULL;
    struct ksu_protected_list *old_list;
    u32 i, kept = 0;
    int ret = 0;

    if (count > KSU_PROTECTED_PARTITIONS_MAX)
        return -EINVAL;
    if (count && !entries)
        return -EINVAL;

    if (count) {
        new_list = kzalloc(struct_size(new_list, entries, count), GFP_KERNEL);
        if (!new_list)
            return -ENOMEM;
    }

    for (i = 0; i < count; i++) {
        dev_t dev, disk_dev;
        u32 j;
        bool duplicate = false;

        if (!entries[i].major || !protect_partitions_name_valid(entries[i].name)) {
            ret = -EINVAL;
            goto out_free;
        }
        dev = MKDEV(entries[i].major, entries[i].minor);

        for (j = 0; j < kept; j++) {
            if (new_list->entries[j].dev == dev) {
                duplicate = true;
                break;
            }
        }
        if (duplicate)
            continue;

        ret = protect_partitions_disk_dev(&entries[i], dev, &disk_dev);
        if (ret)
            goto out_free;

        new_list->entries[kept].dev = dev;
        new_list->entries[kept].disk_dev = disk_dev;
        if (entries[i].name[0])
            strscpy(new_list->entries[kept].name, entries[i].name, KSU_PROTECTED_PARTITION_NAME_LEN);
        else
            snprintf(new_list->entries[kept].name, KSU_PROTECTED_PARTITION_NAME_LEN, "%u:%u", entries[i].major,
                     entries[i].minor);
        kept++;
    }
    if (new_list)
        new_list->count = kept;

    mutex_lock(&ksu_protected_list_lock);
    old_list = rcu_dereference_protected(ksu_protected_list, lockdep_is_held(&ksu_protected_list_lock));
    rcu_assign_pointer(ksu_protected_list, new_list);
    mutex_unlock(&ksu_protected_list_lock);
    if (old_list)
        kfree_rcu(old_list, rcu);

    pr_info("protect_partitions: %u partition(s) selected\n", kept);
    return 0;

out_free:
    kfree(new_list);
    return ret;
}

int ksu_protect_partitions_get(struct ksu_protected_partition *entries, u32 capacity, u32 *count)
{
    struct ksu_protected_list *list;
    u32 i, total;

    rcu_read_lock();
    list = rcu_dereference(ksu_protected_list);
    total = list ? list->count : 0;
    *count = total;
    if (total > capacity) {
        rcu_read_unlock();
        return -ENOSPC;
    }
    for (i = 0; i < total; i++) {
        entries[i].major = MAJOR(list->entries[i].dev);
        entries[i].minor = MINOR(list->entries[i].dev);
        entries[i].disk_major = MAJOR(list->entries[i].disk_dev);
        entries[i].disk_minor = MINOR(list->entries[i].disk_dev);
        strscpy(entries[i].name, list->entries[i].name, KSU_PROTECTED_PARTITION_NAME_LEN);
    }
    rcu_read_unlock();
    return 0;
}

static int protect_partitions_feature_get(u64 *value)
{
    *value = protect_partitions_enabled() ? 1 : 0;
    return 0;
}

static int protect_partitions_feature_set(u64 value)
{
    bool enable = value != 0;

    if (enable == protect_partitions_enabled())
        return 0;

    if (enable) {
#if LINUX_VERSION_CODE >= KERNEL_VERSION(5, 10, 0)
        int ret = protect_partitions_install_hooks();

        if (ret)
            return ret;
#endif
#ifdef KSU_COMPAT_USE_STATIC_KEY
        static_branch_enable(&ksu_protect_partitions_enabled);
#else
        ksu_protect_partitions_enabled = true;
#endif
    } else {
#ifdef KSU_COMPAT_USE_STATIC_KEY
        static_branch_disable(&ksu_protect_partitions_enabled);
#else
        ksu_protect_partitions_enabled = false;
#endif
    }
    pr_info("protect_partitions: set to %d\n", enable);
    return 0;
}

static const struct ksu_feature_handler protect_partitions_handler = {
    .feature_id = KSU_FEATURE_PROTECT_PARTITIONS,
    .name = "protect_partitions",
    .get_handler = protect_partitions_feature_get,
    .set_handler = protect_partitions_feature_set,
};

void __init ksu_protect_partitions_init(void)
{
    if (ksu_register_feature_handler(&protect_partitions_handler))
        pr_err("Failed to register protect_partitions feature handler\n");
}

void __exit ksu_protect_partitions_exit(void)
{
    struct ksu_protected_list *list;

    protect_partitions_feature_set(0);
    ksu_unregister_feature_handler(KSU_FEATURE_PROTECT_PARTITIONS);
#if LINUX_VERSION_CODE >= KERNEL_VERSION(5, 10, 0)
    protect_partitions_remove_hooks();
#endif

    mutex_lock(&ksu_protected_list_lock);
    list = rcu_dereference_protected(ksu_protected_list, lockdep_is_held(&ksu_protected_list_lock));
    RCU_INIT_POINTER(ksu_protected_list, NULL);
    mutex_unlock(&ksu_protected_list_lock);
    if (list) {
        synchronize_rcu();
        kfree(list);
    }
}
