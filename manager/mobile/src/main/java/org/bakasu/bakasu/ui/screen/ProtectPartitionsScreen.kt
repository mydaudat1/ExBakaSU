package org.bakasu.bakasu.ui.screen

import android.text.format.Formatter
import androidx.compose.foundation.layout.Box
import androidx.compose.foundation.layout.PaddingValues
import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.lazy.LazyColumn
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.twotone.Save
import androidx.compose.material.icons.twotone.Shield
import androidx.compose.material3.Checkbox
import androidx.compose.material3.ExperimentalMaterial3Api
import androidx.compose.material3.ExperimentalMaterial3ExpressiveApi
import androidx.compose.material3.ExtendedFloatingActionButton
import androidx.compose.material3.Icon
import androidx.compose.material3.LoadingIndicator
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.OutlinedTextField
import androidx.compose.material3.Scaffold
import androidx.compose.material3.Text
import androidx.compose.material3.TopAppBarDefaults
import androidx.compose.runtime.Composable
import androidx.compose.runtime.LaunchedEffect
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.input.nestedscroll.nestedScroll
import androidx.compose.ui.platform.LocalContext
import androidx.compose.ui.platform.LocalResources
import androidx.compose.ui.res.stringResource
import androidx.compose.ui.unit.dp
import androidx.lifecycle.compose.collectAsStateWithLifecycle
import kotlinx.coroutines.flow.collectLatest
import org.bakasu.bakasu.R
import org.bakasu.bakasu.ui.component.AppTopAppBar
import org.bakasu.bakasu.ui.component.SwipeableSnackbarHost
import org.bakasu.bakasu.ui.component.WarningCard
import org.bakasu.bakasu.ui.component.settings.AppBackButton
import org.bakasu.bakasu.ui.component.settings.SettingsBaseWidget
import org.bakasu.bakasu.ui.component.settings.lazySegmentColumn
import org.bakasu.bakasu.ui.navigation.LocalNavigator
import org.bakasu.bakasu.ui.theme.ScreenEdgePadding
import org.bakasu.bakasu.ui.util.LocalSnackbarHost
import org.bakasu.bakasu.ui.util.adaptiveScaffoldWindowInsets
import org.bakasu.bakasu.ui.util.showReplacingSnackbar
import org.bakasu.bakasu.ui.viewmodel.ProtectPartitionsUiAction
import org.bakasu.bakasu.ui.viewmodel.ProtectPartitionsUiEvent
import org.bakasu.bakasu.ui.viewmodel.ProtectPartitionsViewModel
import org.koin.compose.viewmodel.koinViewModel

@OptIn(ExperimentalMaterial3Api::class, ExperimentalMaterial3ExpressiveApi::class)
@Composable
fun ProtectPartitionsScreen() {
    val viewModel = koinViewModel<ProtectPartitionsViewModel>()
    val uiState by viewModel.state.collectAsStateWithLifecycle()
    val scrollBehavior = TopAppBarDefaults.exitUntilCollapsedScrollBehavior()
    val snackBarHost = LocalSnackbarHost.current
    val resources = LocalResources.current
    val context = LocalContext.current
    var query by remember { mutableStateOf("") }

    LaunchedEffect(viewModel, resources) {
        viewModel.events.collectLatest { event ->
            when (event) {
                is ProtectPartitionsUiEvent.Message ->
                    snackBarHost.showReplacingSnackbar(resources.getString(event.message))
            }
        }
    }

    val visiblePartitions = uiState.partitions.filter { partition ->
        query.isBlank() ||
            partition.name.contains(query, ignoreCase = true) ||
            partition.path.contains(query, ignoreCase = true)
    }

    Scaffold(
        contentWindowInsets = adaptiveScaffoldWindowInsets(),
        topBar = {
            AppTopAppBar(
                title = {
                    Text(stringResource(R.string.settings_protect_partitions))
                },
                navigationIcon = {
                    val navigator = LocalNavigator.current
                    AppBackButton(
                        onClick = {
                            navigator.pop()
                        },
                    )
                },
                scrollBehavior = scrollBehavior,
            )
        },
        floatingActionButton = {
            ExtendedFloatingActionButton(
                onClick = {
                    if (!uiState.isSaving) {
                        viewModel.dispatch(ProtectPartitionsUiAction.Save)
                    }
                },
                icon = {
                    Icon(Icons.TwoTone.Save, contentDescription = null)
                },
                text = {
                    Text(
                        stringResource(
                            R.string.protect_partitions_selected_count,
                            uiState.selectedNames.size,
                        ),
                    )
                },
            )
        },
        snackbarHost = { SwipeableSnackbarHost(hostState = snackBarHost) },
        containerColor = Color.Transparent,
        contentColor = MaterialTheme.colorScheme.onSurface,
    ) { paddingValues ->
        if (uiState.isLoading) {
            Box(
                modifier = Modifier
                    .fillMaxSize()
                    .nestedScroll(scrollBehavior.nestedScrollConnection),
                contentAlignment = Alignment.Center,
            ) {
                LoadingIndicator()
            }
        } else {
            LazyColumn(
                modifier = Modifier.fillMaxSize().nestedScroll(scrollBehavior.nestedScrollConnection),
                contentPadding = PaddingValues(
                    top = paddingValues.calculateTopPadding() + 5.dp,
                    start = 0.dp,
                    end = 0.dp,
                    bottom = paddingValues.calculateBottomPadding() + 72.dp + 5.dp + 5.dp,
                ),
            ) {
                item {
                    WarningCard(
                        modifier = Modifier.padding(horizontal = ScreenEdgePadding),
                        message = stringResource(R.string.protect_partitions_warning),
                        shape = RoundedCornerShape(16.dp),
                        color = MaterialTheme.colorScheme.primaryContainer,
                    )
                    Spacer(modifier = Modifier.height(16.dp))
                    OutlinedTextField(
                        value = query,
                        onValueChange = { query = it },
                        label = { Text(stringResource(R.string.protect_partitions_search)) },
                        singleLine = true,
                        modifier = Modifier
                            .fillMaxWidth()
                            .padding(horizontal = ScreenEdgePadding),
                    )
                    Spacer(modifier = Modifier.height(16.dp))
                }

                if (visiblePartitions.isEmpty()) {
                    item {
                        WarningCard(
                            modifier = Modifier.padding(horizontal = ScreenEdgePadding),
                            message = stringResource(R.string.protect_partitions_empty),
                            shape = RoundedCornerShape(16.dp),
                            color = MaterialTheme.colorScheme.secondaryContainer,
                        )
                    }
                }

                lazySegmentColumn(
                    visiblePartitions,
                    key = { _, partition -> partition.device },
                ) { _, partition ->
                    val checked = partition.name in uiState.selectedNames
                    SettingsBaseWidget(
                        icon = Icons.TwoTone.Shield,
                        title = partition.name,
                        description = "${partition.path} · ${partition.device} · " +
                            Formatter.formatFileSize(context, partition.sizeBytes),
                        selected = checked,
                        onClick = {
                            viewModel.dispatch(ProtectPartitionsUiAction.Toggle(partition.name))
                        },
                        trailingContent = {
                            Checkbox(
                                checked = checked,
                                onCheckedChange = {
                                    viewModel.dispatch(
                                        ProtectPartitionsUiAction.Toggle(partition.name),
                                    )
                                },
                            )
                        },
                    )
                }
            }
        }
    }
}
