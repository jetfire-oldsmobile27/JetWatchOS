package com.jetfire_oldsmobile.jetwatchapp.ui.screens

import androidx.compose.foundation.layout.*
import androidx.compose.foundation.lazy.LazyColumn
import androidx.compose.foundation.rememberScrollState
import androidx.compose.foundation.verticalScroll
import androidx.compose.material3.*
import androidx.compose.runtime.*
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.res.stringResource
import androidx.compose.ui.unit.dp
import androidx.lifecycle.compose.collectAsStateWithLifecycle
import com.jetfire_oldsmobile.jetwatchapp.R
import com.jetfire_oldsmobile.jetwatchapp.hub.WatchHub
import com.jetfire_oldsmobile.jetwatchapp.proto.AlarmItem
import com.jetfire_oldsmobile.jetwatchapp.ui.CmdButton
import com.jetfire_oldsmobile.jetwatchapp.ui.CmdOutlinedButton
import com.jetfire_oldsmobile.jetwatchapp.ui.InlineSpinner
import com.jetfire_oldsmobile.jetwatchapp.ui.SectionCard
import com.jetfire_oldsmobile.jetwatchapp.ui.WatchViewModel
import kotlinx.coroutines.launch

@OptIn(ExperimentalMaterial3Api::class, ExperimentalLayoutApi::class)
@Composable
fun ControlScreen(vm: WatchViewModel) {
    val st by vm.state.collectAsStateWithLifecycle()
    val cfg by vm.settings.collectAsStateWithLifecycle()

    var brightness by remember(cfg.brightness) { mutableFloatStateOf(cfg.brightness.toFloat()) }
    var goal by remember(cfg.goal) { mutableFloatStateOf(cfg.goal.toFloat()) }
    var editAlarm by remember { mutableStateOf<AlarmItem?>(null) }
    var confirmBtOff by remember { mutableStateOf(false) }

    val pBright = "brightness" in st.inFlightCmds
    val pTimeo  = "timeout" in st.inFlightCmds
    val pAlarm  = "alarm_set" in st.inFlightCmds
    val pNotify = "notify" in st.inFlightCmds
    val pPing   = "ping" in st.inFlightCmds
    val pTimeS  = "time_sync" in st.inFlightCmds
    val pPower  = "power_save" in st.inFlightCmds

    LazyColumn(
        Modifier.fillMaxSize().padding(horizontal = 16.dp),
        verticalArrangement = Arrangement.spacedBy(14.dp),
    ) {
        item { Spacer(Modifier.height(8.dp)) }

        item {
            SectionCard(stringResource(R.string.ctrl_display)) {
                Text(stringResource(R.string.ctrl_brightness, brightness.toInt()))
                Slider(
                    value = brightness,
                    onValueChange = { brightness = it },
                    valueRange = 20f..255f,
                    enabled = !pBright,
                    onValueChangeFinished = {
                        if (!pBright) vm.cmd("Brightness", "brightness", mapOf("v" to brightness.toInt())) {
                            vm.update { s -> s.copy(brightness = brightness.toInt()) }
                        }
                    },
                )
                if (pBright) Row(verticalAlignment = Alignment.CenterVertically) {
                    InlineSpinner(Modifier.size(12.dp)); Spacer(Modifier.width(6.dp))
                    Text("Sending…", style = MaterialTheme.typography.labelSmall)
                }
                Text(stringResource(R.string.ctrl_timeout))
                FlowRow(horizontalArrangement = Arrangement.spacedBy(8.dp)) {
                    listOf(0 to stringResource(R.string.ctrl_never), 15 to "15 s", 30 to "30 s", 60 to "60 s")
                        .forEach { (s, label) ->
                            FilterChip(
                                selected = cfg.timeoutS == s,
                                enabled = !pTimeo,
                                onClick = {
                                    if (!pTimeo) vm.cmd("Timeout", "timeout", mapOf("s" to s)) {
                                        vm.update { c -> c.copy(timeoutS = s) }
                                    }
                                },
                                label = { Text(label) },
                            )
                        }
                    if (pTimeo) InlineSpinner(Modifier.size(12.dp))
                }
            }
        }

        item {
            SectionCard("Питание") {
                Row(verticalAlignment = Alignment.CenterVertically) {
                    Column(Modifier.weight(1f)) {
                        Text("Энергосбережение")
                        Text("160 МГц на экране, 80 МГц в простое; BLE остаётся включённым",
                            style = MaterialTheme.typography.labelSmall,
                            color = MaterialTheme.colorScheme.onSurfaceVariant)
                    }
                    Switch(
                        checked = st.powerSave,
                        enabled = !pPower,
                        onCheckedChange = { on ->
                            vm.cmd("Power save", "power_save", mapOf("on" to on)) {
                                WatchHub.scope.launch { WatchHub.syncAll() }
                            }
                        },
                    )
                }
                if (pPower) InlineSpinner(Modifier.size(12.dp))
            }
        }

        item {
            SectionCard(stringResource(R.string.ctrl_alarms)) {
                val a = st.alarms.sortedBy { it.idx }.firstOrNull()
                if (a == null) {
                    Text(stringResource(R.string.ctrl_alarm_none))
                } else {
                    Row(Modifier.fillMaxWidth(), verticalAlignment = Alignment.CenterVertically) {
                        Column(Modifier.weight(1f)) {
                            Text("%02d:%02d".format(a.h, a.m), style = MaterialTheme.typography.titleLarge)
                            Text(if (a.en) "включён" else "выключен",
                                style = MaterialTheme.typography.bodySmall)
                        }
                        TextButton(onClick = { editAlarm = a }, enabled = !pAlarm) {
                            Text(stringResource(R.string.ctrl_alarm_edit))
                        }
                        Switch(
                            checked = a.en,
                            enabled = !pAlarm,
                            onCheckedChange = { en -> sendAlarm(vm, a.copy(en = en)) },
                        )
                    }
                }
                if (pAlarm) {
                    Row(verticalAlignment = Alignment.CenterVertically) {
                        InlineSpinner(Modifier.size(12.dp)); Spacer(Modifier.width(6.dp))
                        Text("Saving…", style = MaterialTheme.typography.labelSmall)
                    }
                }
                if (a == null) CmdOutlinedButton(
                    text = stringResource(R.string.ctrl_alarm_add),
                    pending = pAlarm,
                ) { editAlarm = AlarmItem(0, 7, 0, true, 0) }
            }
        }

        item {
            SectionCard(stringResource(R.string.ctrl_phone_to_watch)) {
                CmdOutlinedButton(
                    text = stringResource(R.string.ctrl_test_notif),
                    pending = pNotify,
                ) {
                    vm.cmd("Test notification", "notify",
                        mapOf("app" to "JetWatch", "title" to "Test",
                            "body" to "Hello from phone", "ico" to "app"))
                }
                Row(horizontalArrangement = Arrangement.spacedBy(8.dp)) {
                    CmdOutlinedButton(text = stringResource(R.string.ctrl_ping), pending = pPing) {
                        vm.cmd("Ping", "ping")
                    }
                    CmdOutlinedButton(text = stringResource(R.string.ctrl_time_sync), pending = pTimeS) {
                        vm.cmd("Time sync", "time_sync",
                            mapOf("unix" to System.currentTimeMillis() / 1000))
                    }
                }
                CmdOutlinedButton(text = stringResource(R.string.ctrl_bt_off), pending = false) {
                    confirmBtOff = true
                }
            }
        }

        item {
            SectionCard(stringResource(R.string.ctrl_app_settings)) {
                Text(stringResource(R.string.ctrl_goal, goal.toInt()))
                Slider(goal, { goal = it },
                    valueRange = 2000f..30000f, steps = 55,
                    onValueChangeFinished = { vm.update { c -> c.copy(goal = goal.toInt()) } })
                Text(stringResource(R.string.ctrl_sync_interval))
                FlowRow(horizontalArrangement = Arrangement.spacedBy(8.dp)) {
                    listOf(5, 15, 30, 60).forEach { m ->
                        FilterChip(cfg.syncIntervalMin == m,
                            { vm.update { c -> c.copy(syncIntervalMin = m) } },
                            label = { Text(stringResource(R.string.ctrl_min, m)) })
                    }
                }
                OutlinedButton(onClick = { vm.forget() }) {
                    Text(stringResource(R.string.ctrl_forget))
                }
            }
        }
        item { Spacer(Modifier.height(16.dp)) }
    }

    editAlarm?.let { a ->
        AlarmDialog(a,
            onDismiss = { editAlarm = null },
            onSave = { sendAlarm(vm, it); editAlarm = null })
    }
    if (confirmBtOff) AlertDialog(
        onDismissRequest = { confirmBtOff = false },
        title = { Text(stringResource(R.string.ctrl_bt_off_title)) },
        text = { Text(stringResource(R.string.ctrl_bt_off_text)) },
        confirmButton = {
            TextButton(onClick = {
                confirmBtOff = false
                vm.cmd("Watch BT", "bt", mapOf("on" to false))
            }) { Text(stringResource(R.string.ctrl_bt_off_confirm)) }
        },
        dismissButton = {
            TextButton(onClick = { confirmBtOff = false }) {
                Text(stringResource(R.string.ctrl_cancel))
            }
        },
    )
}

private fun sendAlarm(vm: WatchViewModel, a: AlarmItem) {
    vm.cmd("Alarm", "alarm_set",
        mapOf("idx" to 0, "h" to a.h, "m" to a.m, "en" to a.en)) {
        WatchHub.scope.launch { WatchHub.syncAll() }
    }
}

@OptIn(ExperimentalMaterial3Api::class)
@Composable
private fun AlarmDialog(a: AlarmItem, onDismiss: () -> Unit, onSave: (AlarmItem) -> Unit) {
    val ts = rememberTimePickerState(a.h, a.m, true)
    AlertDialog(
        onDismissRequest = onDismiss,
        confirmButton = {
            TextButton(onClick = { onSave(a.copy(h = ts.hour, m = ts.minute, en = true)) }) {
                Text(stringResource(R.string.ctrl_save))
            }
        },
        dismissButton = {
            TextButton(onClick = onDismiss) { Text(stringResource(R.string.ctrl_cancel)) }
        },
        text = {
            Column(Modifier.verticalScroll(rememberScrollState()),
                horizontalAlignment = Alignment.CenterHorizontally) {
                TimePicker(ts)
            }
        },
    )
}
