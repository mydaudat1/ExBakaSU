#ifndef __KSU_H_PROTECT_PARTITIONS
#define __KSU_H_PROTECT_PARTITIONS

#include <linux/types.h>

struct inode;
struct file;
struct vm_area_struct;
struct ksu_protected_partition;

// "Protect selected partitions": while KSU_FEATURE_PROTECT_PARTITIONS is
// enabled, raw writes to the block-device partitions selected through
// KSU_IOCTL_MANAGE_PROTECTED_PARTITIONS are refused with -EROFS at the
// LSM layer, root included. See uapi/supercall.h for the full contract.

void ksu_protect_partitions_init(void);
void ksu_protect_partitions_exit(void);

// Replace the selected partition list atomically. @entries is a kernel
// buffer of @count entries (0 clears the list).
int ksu_protect_partitions_set(const struct ksu_protected_partition *entries, u32 count);

// Copy the current list into a kernel buffer. Returns -ENOSPC (with
// *@count set to the required capacity) when @capacity is too small.
int ksu_protect_partitions_get(struct ksu_protected_partition *entries, u32 capacity, u32 *count);

// LSM hook handlers. On kernel >= 5.10 they are installed by patching the
// SELinux LSM slots (all hook modes); on older kernels lsm_hooks.c
// registers them with security_add_hooks() / the legacy ops table.
int ksu_protect_partitions_file_open(struct file *file);
int ksu_protect_partitions_inode_permission(struct inode *inode, int mask);
int ksu_protect_partitions_file_permission(struct file *file, int mask);
int ksu_protect_partitions_mmap_file(struct file *file, unsigned long reqprot, unsigned long prot,
                                     unsigned long flags);
int ksu_protect_partitions_file_mprotect(struct vm_area_struct *vma, unsigned long reqprot, unsigned long prot);
int ksu_protect_partitions_file_ioctl(struct file *file, unsigned int cmd, unsigned long arg);

#endif
