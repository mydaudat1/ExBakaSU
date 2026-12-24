//! "Protect selected partitions" (KSU_FEATURE_PROTECT_PARTITIONS).
//!
//! The kernel driver blocks raw writes to a selected set of block-device
//! partitions while the feature is enabled. This module owns the
//! userspace side: enumerating every partition on the device (not just
//! system partitions), resolving the user's selection to device numbers,
//! pushing it to the driver, and persisting it so it is re-applied on
//! every boot before the feature switch is turned on.

use std::{
    collections::{HashMap, HashSet},
    fs,
    os::unix::fs::{FileTypeExt, MetadataExt},
    path::{Path, PathBuf},
};

use anyhow::{Context, Result, bail};
use const_format::concatcp;

use crate::{android::ksucalls, defs};

const BY_NAME_DIR: &str = "/dev/block/by-name";
const CONFIG_PATH: &str = concatcp!(defs::WORKING_DIR, ".protect_partitions");

#[derive(Debug, Clone)]
pub struct PartitionInfo {
    /// Display/selection name: the by-name name when there is one,
    /// otherwise the kernel device name (e.g. `sda1`, `dm-0`).
    pub name: String,
    pub path: PathBuf,
    pub major: u32,
    pub minor: u32,
    pub size_bytes: Option<u64>,
    pub selected: bool,
}

fn decode_dev(rdev: u64) -> (u32, u32) {
    let major = ((rdev >> 8) & 0xfff) | ((rdev >> 32) & !0xfff);
    let minor = (rdev & 0xff) | ((rdev >> 12) & !0xff);
    (major as u32, minor as u32)
}

fn block_device_number(path: &Path) -> Result<(u32, u32)> {
    let metadata =
        fs::metadata(path).with_context(|| format!("partition {} not found", path.display()))?;
    if !metadata.file_type().is_block_device() {
        bail!("{} is not a block device", path.display());
    }
    Ok(decode_dev(metadata.rdev()))
}

/// Sizes from /proc/partitions, keyed by (major, minor).
fn partition_sizes() -> HashMap<(u32, u32), u64> {
    let mut sizes = HashMap::new();
    if let Ok(content) = fs::read_to_string("/proc/partitions") {
        for line in content.lines() {
            let fields: Vec<&str> = line.split_whitespace().collect();
            if fields.len() != 4 {
                continue;
            }
            if let (Ok(major), Ok(minor), Ok(blocks)) = (
                fields[0].parse::<u32>(),
                fields[1].parse::<u32>(),
                fields[2].parse::<u64>(),
            ) {
                sizes.insert((major, minor), blocks * 1024);
            }
        }
    }
    sizes
}

/// Every block-device partition we can find: all /dev/block/by-name
/// entries plus anything else in /proc/partitions (whole disks, logical
/// dm partitions, external cards, ...), deduplicated by device number.
pub fn list_partitions() -> Result<Vec<PartitionInfo>> {
    let sizes = partition_sizes();
    let saved_list = load_saved().unwrap_or_default();
    let saved: HashSet<String> = saved_list.iter().cloned().collect();
    // The persisted selection is what the manager edits, so it decides
    // the `selected` flag: resolve each saved identifier to its own
    // device only, without the whole-disk expansion. Using the
    // driver's list here would mark every partition of a selected
    // whole disk as individually selected, and saving from the
    // manager would then persist all of them one by one (after which
    // unselecting the disk no longer unprotects its partitions).
    // Only fall back to the driver's list when nothing is persisted
    // (e.g. the config file was removed while protection is active).
    let selected_devices: HashSet<(u32, u32)> = if saved_list.is_empty() {
        ksucalls::get_protected_partitions()
            .unwrap_or_default()
            .iter()
            .map(|p| (p.major, p.minor))
            .collect()
    } else {
        saved_list
            .iter()
            .filter_map(|identifier| {
                let path = resolve_path(identifier).ok()?;
                block_device_number(&path).ok()
            })
            .collect()
    };

    let mut partitions: Vec<PartitionInfo> = Vec::new();
    let mut seen: HashSet<(u32, u32)> = HashSet::new();

    if let Ok(entries) = fs::read_dir(BY_NAME_DIR) {
        for entry in entries.flatten() {
            let name = entry.file_name().to_string_lossy().into_owned();
            let path = entry.path();
            let Ok((major, minor)) = block_device_number(&path) else {
                continue;
            };
            if !seen.insert((major, minor)) {
                continue;
            }
            partitions.push(PartitionInfo {
                selected: saved.contains(&name) || selected_devices.contains(&(major, minor)),
                size_bytes: sizes.get(&(major, minor)).copied(),
                name,
                path,
                major,
                minor,
            });
        }
    }

    if let Ok(content) = fs::read_to_string("/proc/partitions") {
        for line in content.lines() {
            let fields: Vec<&str> = line.split_whitespace().collect();
            if fields.len() != 4 {
                continue;
            }
            let (Ok(major), Ok(minor)) = (fields[0].parse::<u32>(), fields[1].parse::<u32>())
            else {
                continue;
            };
            if !seen.insert((major, minor)) {
                continue;
            }
            let name = fields[3].to_string();
            let path = [format!("/dev/block/{name}"), format!("/dev/{name}")]
                .into_iter()
                .map(PathBuf::from)
                .find(|p| p.exists())
                .unwrap_or_else(|| PathBuf::from(format!("/dev/block/{name}")));
            partitions.push(PartitionInfo {
                selected: saved.contains(&name) || selected_devices.contains(&(major, minor)),
                size_bytes: sizes.get(&(major, minor)).copied(),
                name,
                path,
                major,
                minor,
            });
        }
    }

    partitions.sort_by(|a, b| a.name.cmp(&b.name));
    Ok(partitions)
}

/// Locate the device node for a selection entry (by-name name,
/// device name, or full path).
fn resolve_path(identifier: &str) -> Result<PathBuf> {
    if identifier.is_empty() || identifier.chars().any(char::is_whitespace) {
        bail!("invalid partition name: {identifier:?}");
    }
    let candidates: Vec<PathBuf> = if identifier.contains('/') {
        vec![PathBuf::from(identifier)]
    } else {
        vec![
            PathBuf::from(format!("{BY_NAME_DIR}/{identifier}")),
            PathBuf::from(format!("/dev/block/{identifier}")),
            PathBuf::from(format!("/dev/{identifier}")),
        ]
    };
    candidates
        .into_iter()
        .find(|p| p.exists())
        .with_context(|| format!("partition {identifier} not found"))
}

/// Resolve a selection entry (by-name name, device name, or full path)
/// to the driver's (major, minor, label) form plus the identifier to
/// persist. The persisted form is re-resolved on every boot, so device
/// numbers may change between boots.
///
/// Selecting a whole disk expands to the disk plus every partition on
/// it: the driver blocks writes to the disk node and to each selected
/// partition node, so protecting only the disk would still let a raw
/// write through a partition node modify the disk. Only the original
/// identifier is persisted, so the expansion is re-derived (and picks
/// up partition-table changes) on every apply.
fn resolve(identifier: &str) -> Result<(Vec<ksucalls::ProtectedPartition>, String)> {
    let path = resolve_path(identifier)?;
    let (major, minor) = block_device_number(&path)?;
    let (disk_major, disk_minor) = parent_disk_number(&path).unwrap_or((0, 0));

    // Label shown in kernel logs / listings: prefer the by-name name.
    let label = if identifier.contains('/') {
        path.file_name()
            .map(|n| n.to_string_lossy().into_owned())
            .unwrap_or_else(|| identifier.to_string())
    } else {
        identifier.to_string()
    };
    let mut partitions = vec![ksucalls::ProtectedPartition {
        major,
        minor,
        disk_major,
        disk_minor,
        name: label,
    }];
    if disk_major == 0 && disk_minor == 0 {
        partitions.extend(child_partitions(&path, major, minor));
    }
    Ok((partitions, identifier.to_string()))
}

/// Every partition of the whole disk at `path`, via sysfs: partition
/// devices appear as child directories of the disk's sysfs directory
/// and carry a `partition` file. Empty for partitions themselves and
/// for stacked devices (dm, loop), which have no partition children.
fn child_partitions(
    path: &Path,
    disk_major: u32,
    disk_minor: u32,
) -> Vec<ksucalls::ProtectedPartition> {
    let mut children = Vec::new();
    let Ok(canonical) = fs::canonicalize(path) else {
        return children;
    };
    let Some(device_name) = canonical.file_name().and_then(|n| n.to_str()) else {
        return children;
    };
    let sysfs = PathBuf::from(format!("/sys/class/block/{device_name}"));
    if sysfs.join("partition").exists() {
        return children;
    }
    let Ok(sysfs) = fs::canonicalize(&sysfs) else {
        return children;
    };
    let Ok(entries) = fs::read_dir(&sysfs) else {
        return children;
    };
    for entry in entries.flatten() {
        let child = entry.path();
        if !child.join("partition").exists() {
            continue;
        }
        let Some(name) = child.file_name().and_then(|n| n.to_str()) else {
            continue;
        };
        let Ok(dev) = fs::read_to_string(child.join("dev")) else {
            continue;
        };
        let Some((major, minor)) = dev.trim().split_once(':') else {
            continue;
        };
        let (Ok(major), Ok(minor)) = (major.parse(), minor.parse()) else {
            continue;
        };
        children.push(ksucalls::ProtectedPartition {
            major,
            minor,
            disk_major,
            disk_minor,
            name: name.to_string(),
        });
    }
    children.sort_by(|a, b| a.name.cmp(&b.name));
    children
}

/// Device number of the whole disk containing the partition at `path`,
/// via sysfs: /sys/class/block/<dev> is a partition iff it has a
/// `partition` file, and its parent directory is the disk. Returns
/// None for whole disks and stacked devices (dm, loop), where the
/// device itself is the outermost node userspace can write to.
fn parent_disk_number(path: &Path) -> Option<(u32, u32)> {
    let canonical = fs::canonicalize(path).ok()?;
    let device_name = canonical.file_name()?.to_str()?;
    let sysfs = PathBuf::from(format!("/sys/class/block/{device_name}"));
    if !sysfs.join("partition").exists() {
        return None;
    }
    let parent = fs::canonicalize(&sysfs).ok()?.parent()?.to_path_buf();
    let parent_name = parent.file_name()?.to_str()?;
    let dev = fs::read_to_string(format!("/sys/class/block/{parent_name}/dev")).ok()?;
    let (major, minor) = dev.trim().split_once(':')?;
    Some((major.parse().ok()?, minor.parse().ok()?))
}

pub fn load_saved() -> Result<Vec<String>> {
    let path = Path::new(CONFIG_PATH);
    if !path.exists() {
        return Ok(Vec::new());
    }
    let content = fs::read_to_string(path).context("failed to read protected partitions config")?;
    Ok(content
        .lines()
        .map(str::trim)
        .filter(|line| !line.is_empty() && !line.starts_with('#'))
        .map(str::to_string)
        .collect())
}

fn save_saved(identifiers: &[String]) -> Result<()> {
    crate::android::utils::ensure_dir_exists(Path::new(defs::WORKING_DIR))?;
    let mut content = String::from("# Partitions protected by protect_partitions, one per line\n");
    for identifier in identifiers {
        content.push_str(identifier);
        content.push('\n');
    }
    fs::write(CONFIG_PATH, content).context("failed to save protected partitions config")?;
    Ok(())
}

/// Replace the selection: resolve everything first (so a bad entry
/// changes nothing), push it to the driver, then persist it.
pub fn set_selection(identifiers: &[String]) -> Result<usize> {
    let mut partitions = Vec::new();
    let mut saved = Vec::new();
    let mut seen = HashSet::new();
    for identifier in identifiers {
        let (resolved, saved_id) = resolve(identifier)?;
        for partition in resolved {
            if seen.insert((partition.major, partition.minor)) {
                partitions.push(partition);
            }
        }
        // Persist every explicit selection, even one already covered
        // by an earlier whole-disk expansion: dropping it would make
        // the saved selection depend on argument order, and removing
        // the disk later would silently unprotect a partition the
        // user had also selected on its own.
        if !saved.contains(&saved_id) {
            saved.push(saved_id);
        }
    }
    ksucalls::set_protected_partitions(&partitions)
        .context("failed to set protected partitions in driver")?;
    save_saved(&saved)?;
    Ok(partitions.len())
}

pub fn clear_selection() -> Result<()> {
    ksucalls::set_protected_partitions(&[])
        .context("failed to clear protected partitions in driver")?;
    save_saved(&[])
}

/// Push the persisted selection to the driver. Entries whose device is
/// missing right now (removed card, not-yet-created logical partition)
/// are skipped with a warning instead of failing the whole apply.
pub fn apply_saved() -> Result<usize> {
    let saved = load_saved()?;
    if saved.is_empty() {
        // Nothing selected; also keeps old kernels without the ioctl
        // from logging an error on every boot.
        return Ok(0);
    }
    let mut partitions = Vec::new();
    let mut seen = HashSet::new();
    for identifier in &saved {
        match resolve(identifier) {
            Ok((resolved, _)) => {
                for partition in resolved {
                    if seen.insert((partition.major, partition.minor)) {
                        partitions.push(partition);
                    }
                }
            }
            Err(err) => {
                log::warn!("protect_partitions: skipping {identifier}: {err:#}");
            }
        }
    }
    ksucalls::set_protected_partitions(&partitions)
        .context("failed to apply protected partitions to driver")?;
    Ok(partitions.len())
}

/// `name<TAB>path<TAB>major:minor<TAB>size_bytes<TAB>selected` per line,
/// for the manager to parse.
pub fn print_partitions() -> Result<()> {
    for partition in list_partitions()? {
        println!(
            "{}\t{}\t{}:{}\t{}\t{}",
            partition.name,
            partition.path.display(),
            partition.major,
            partition.minor,
            partition.size_bytes.unwrap_or(0),
            u8::from(partition.selected),
        );
    }
    Ok(())
}

/// The list currently in the driver: `name<TAB>major:minor` per line.
pub fn print_current() -> Result<()> {
    for partition in ksucalls::get_protected_partitions()? {
        println!(
            "{}\t{}:{}",
            partition.name, partition.major, partition.minor
        );
    }
    Ok(())
}
