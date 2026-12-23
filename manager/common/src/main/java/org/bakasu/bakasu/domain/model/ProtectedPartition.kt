package org.bakasu.bakasu.domain.model

/**
 * A block-device partition that can be selected for
 * "Protect selected partitions". [name] is the by-name name when the
 * partition has one, otherwise the kernel device name (sda1, dm-0, ...);
 * it is also the identifier handed back to ksud when saving a selection.
 */
data class ProtectedPartition(
    val name: String,
    val path: String,
    val device: String,
    val sizeBytes: Long,
    val selected: Boolean,
)
