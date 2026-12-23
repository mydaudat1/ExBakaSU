package org.bakasu.bakasu.ui.viewmodel

import androidx.annotation.StringRes
import androidx.lifecycle.ViewModel
import androidx.lifecycle.viewModelScope
import kotlinx.coroutines.flow.MutableSharedFlow
import kotlinx.coroutines.flow.MutableStateFlow
import kotlinx.coroutines.flow.SharedFlow
import kotlinx.coroutines.flow.StateFlow
import kotlinx.coroutines.flow.asSharedFlow
import kotlinx.coroutines.flow.asStateFlow
import kotlinx.coroutines.flow.update
import kotlinx.coroutines.launch
import org.bakasu.bakasu.R
import org.bakasu.bakasu.domain.model.ProtectedPartition
import org.bakasu.bakasu.domain.usecase.GetProtectablePartitionsUseCase
import org.bakasu.bakasu.domain.usecase.SetProtectedPartitionsUseCase

data class ProtectPartitionsUiState(
    val partitions: List<ProtectedPartition> = emptyList(),
    val selectedNames: Set<String> = emptySet(),
    val isLoading: Boolean = true,
    val isSaving: Boolean = false,
)

sealed interface ProtectPartitionsUiAction {
    data object Refresh : ProtectPartitionsUiAction
    data class Toggle(val name: String) : ProtectPartitionsUiAction
    data object Save : ProtectPartitionsUiAction
}

sealed interface ProtectPartitionsUiEvent {
    data class Message(@param:StringRes val message: Int) : ProtectPartitionsUiEvent
}

class ProtectPartitionsViewModel(
    private val getPartitions: GetProtectablePartitionsUseCase,
    private val setPartitions: SetProtectedPartitionsUseCase,
) : ViewModel() {
    private val mutableState = MutableStateFlow(ProtectPartitionsUiState())
    val state: StateFlow<ProtectPartitionsUiState> = mutableState.asStateFlow()

    private val mutableEvents = MutableSharedFlow<ProtectPartitionsUiEvent>(extraBufferCapacity = 1)
    val events: SharedFlow<ProtectPartitionsUiEvent> = mutableEvents.asSharedFlow()

    init {
        dispatch(ProtectPartitionsUiAction.Refresh)
    }

    fun dispatch(action: ProtectPartitionsUiAction) {
        when (action) {
            ProtectPartitionsUiAction.Refresh -> refresh()
            is ProtectPartitionsUiAction.Toggle -> toggle(action.name)
            ProtectPartitionsUiAction.Save -> save()
        }
    }

    private fun refresh() {
        viewModelScope.launch {
            mutableState.update { it.copy(isLoading = true) }
            val partitions = runCatching { getPartitions() }.getOrDefault(emptyList())
            mutableState.update {
                it.copy(
                    partitions = partitions,
                    selectedNames = partitions.filter { partition -> partition.selected }
                        .map { partition -> partition.name }
                        .toSet(),
                    isLoading = false,
                )
            }
        }
    }

    private fun toggle(name: String) {
        mutableState.update { state ->
            val selected = if (name in state.selectedNames) {
                state.selectedNames - name
            } else {
                state.selectedNames + name
            }
            state.copy(selectedNames = selected)
        }
    }

    private fun save() {
        viewModelScope.launch {
            mutableState.update { it.copy(isSaving = true) }
            val success = runCatching {
                setPartitions(mutableState.value.selectedNames.sorted())
            }.getOrDefault(false)
            mutableState.update { it.copy(isSaving = false) }
            val message = if (success) {
                R.string.protect_partitions_saved
            } else {
                R.string.operation_failed
            }
            mutableEvents.emit(ProtectPartitionsUiEvent.Message(message))
            if (success) refresh()
        }
    }
}
