package org.bakasu.bakasu.domain.usecase

import org.bakasu.bakasu.data.kernel.KernelRepository
import org.bakasu.bakasu.data.shell.KsuCliRepository

class GetKernelStatusUseCase(private val repository: KernelRepository) {
    suspend operator fun invoke() = repository.getStatus()
}

class GetManagerRuntimeInfoUseCase(private val repository: KernelRepository) {
    suspend operator fun invoke() = repository.getManagerRuntimeInfo()
}

class GetKernelFeatureSettingsUseCase(private val repository: KernelRepository) {
    suspend operator fun invoke() = repository.getFeatureSettings()
}

class SetSuEnabledUseCase(private val repository: KernelRepository) {
    suspend operator fun invoke(enabled: Boolean) = repository.setSuEnabled(enabled)
}

class SetKernelUmountEnabledUseCase(private val repository: KernelRepository) {
    suspend operator fun invoke(enabled: Boolean) = repository.setKernelUmountEnabled(enabled)
}

class SetShellSuAdbOnlyEnabledUseCase(private val repository: KernelRepository) {
    suspend operator fun invoke(enabled: Boolean) = repository.setShellSuAdbOnlyEnabled(enabled)
}

class SetProtectPartitionsEnabledUseCase(private val repository: KernelRepository) {
    suspend operator fun invoke(enabled: Boolean) = repository.setProtectPartitionsEnabled(enabled)
}

class GetProtectablePartitionsUseCase(private val repository: KsuCliRepository) {
    suspend operator fun invoke() = repository.getProtectablePartitions()
}

class SetProtectedPartitionsUseCase(private val repository: KsuCliRepository) {
    suspend operator fun invoke(names: List<String>) = repository.setProtectedPartitions(names)
}

class ConfigureSuLogUseCase(private val repository: KernelRepository) {
    suspend operator fun invoke(enabled: Boolean) = repository.setSuLogEnabled(enabled)
}

class SetSelinuxHideEnabledUseCase(private val repository: KernelRepository) {
    suspend operator fun invoke(enabled: Boolean) = repository.setSelinuxHideEnabled(enabled)
}

class SetDefaultUmountModulesUseCase(private val repository: KernelRepository) {
    suspend operator fun invoke(enabled: Boolean) = repository.setDefaultUmountModules(enabled)
}

class IsLateLoadModeUseCase(private val repository: KernelRepository) {
    operator fun invoke() = repository.isLateLoadMode()
}
