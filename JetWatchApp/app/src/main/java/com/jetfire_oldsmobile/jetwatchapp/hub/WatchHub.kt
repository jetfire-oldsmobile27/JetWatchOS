package com.jetfire_oldsmobile.jetwatchapp.hub

import android.annotation.SuppressLint
import android.os.DeadObjectException
import android.content.Context
import android.graphics.Bitmap
import android.util.Base64
import com.jetfire_oldsmobile.jetwatchapp.ble.WatchBle
import com.jetfire_oldsmobile.jetwatchapp.data.Settings
import com.jetfire_oldsmobile.jetwatchapp.data.SettingsStore
import com.jetfire_oldsmobile.jetwatchapp.health.HcStatus
import com.jetfire_oldsmobile.jetwatchapp.health.HealthConnectManager
import com.jetfire_oldsmobile.jetwatchapp.log.AppLog
import com.jetfire_oldsmobile.jetwatchapp.proto.*
import com.jetfire_oldsmobile.jetwatchapp.service.Notif
import kotlinx.coroutines.*
import kotlinx.coroutines.flow.*
import kotlinx.coroutines.sync.Mutex
import kotlinx.coroutines.sync.withLock
import org.json.JSONObject
import java.time.LocalDate
import java.time.ZoneId
import com.jetfire_oldsmobile.jetwatchapp.media.MediaController

data class WatchState(
    val conn: WatchBle.Conn = WatchBle.Conn.Disconnected,
    val serviceRunning: Boolean = false,
    val syncing: Boolean = false,
    val watchSteps: Int? = null,
    val hcSteps: Long = 0,
    val battery: Int? = null,
    val fw: String? = null,
    val lastSync: Long = 0,
    val week: List<DayStepsItem> = emptyList(),
    val alarms: List<AlarmItem> = emptyList(),
    val hcStatus: HcStatus = HcStatus.NoPermission,
    val lastError: String? = null,
    /** Локальная дата, к которой относятся накопленные счётчики. При смене дня сбрасываем. */
    val stepsDate: String = LocalDate.now().toString(),
    val powerSave: Boolean = false,
    val inFlightCmds: Set<String> = emptySet(),
) {
    private lateinit var media: MediaController

    /**
     * Приоритет: телефон (Health Connect, все источники) → данные часов за сегодня → максимум из недели.
     * Никогда не берём меньше уже накопленного за сегодня.
     */
    val todaySteps: Int
        get() {
            val today = LocalDate.now().toString()
            val stale = stepsDate != today
            val fromWatch = if (stale) 0 else (watchSteps ?: 0)
            val fromWeek = week.firstOrNull { it.ymd == today }?.steps ?: 0
            val fromHc = hcSteps.toInt()
            return maxOf(fromWatch, fromWeek, fromHc)
        }
}

/** Process-wide singleton shared by UI, foreground service and notification listener. */
@SuppressLint("StaticFieldLeak")
object WatchHub {
    private lateinit var app: Context
    val scope = CoroutineScope(SupervisorJob() + Dispatchers.Default)
    lateinit var ble: WatchBle
    lateinit var media: MediaController
    lateinit var hc: HealthConnectManager
    private lateinit var store: SettingsStore

    private val _settings = MutableStateFlow(Settings())
    val settings = _settings.asStateFlow()
    private val _state = MutableStateFlow(WatchState())
    val state = _state.asStateFlow()

    private var loopJob: Job? = null
    private var lastArtKey = ""
    private val syncMutex = Mutex()
    private var hcWritable = false

    fun init(ctx: Context) {
        app = ctx.applicationContext
        store = SettingsStore(app)
        _settings.value = store.load()
        ble = WatchBle(app)
        hc = HealthConnectManager(app)
        media = MediaController(app)
        ble.onCommand = { cmd, extra ->
            when (cmd) {
                "media_next"       -> { media.next();       true }
                "media_prev"       -> { media.prev();   true }
                "media_play_pause" -> { media.togglePlayPause();  true }
                "media_vol_up"     -> { media.volumeUp();      true }
                "media_vol_down"   -> { media.volumeDown();    true }
                "media_vol_set"    -> { media.setVolumePercent(extra.optInt("vol", 50)); true }
                "media_seek"       -> { media.seekTo(extra.optLong("pos", 0L)); true }
                else -> false
            }
        }
        ble.conn.onEach { c ->
            AppLog.i("HUB", "connection -> $c")
            if (c != WatchBle.Conn.Ready) lastArtKey = ""  // после реконнекта обложку шлём заново
            _state.update { it.copy(conn = c) }
        }.launchIn(scope)
        ble.events.onEach(::onEvent).launchIn(scope)
    }

    fun updateSettings(block: (Settings) -> Settings) {
        _settings.update(block)
        store.save(_settings.value)
    }

    // ---------- background loop (owned by WatchService) ----------

    fun startLoop() {
        if (loopJob?.isActive == true) return
        _state.update { it.copy(serviceRunning = true) }
        loopJob = scope.launch { runLoop() }
    }

    fun stopLoop() {
        loopJob?.cancel(); loopJob = null
        ble.disconnect()
        _state.update { it.copy(serviceRunning = false) }
    }

    /** Обложка: 80×80 RGB565, кусками по 300 байт (меньше round-trip'ов). */
    private suspend fun sendAlbumArt(title: String, artist: String) {
        val bmp = runCatching { media.albumArt() }.getOrNull()
        val key = "$title|$artist|${bmp?.generationId ?: 0}"
        if (key == lastArtKey) return
        lastArtKey = key
        if (bmp == null) {
            ble.request("art_clear", timeoutMs = 2_000)
            return
        }
        val scaled = Bitmap.createScaledBitmap(bmp, 80, 80, true)
        val px = IntArray(80 * 80)
        scaled.getPixels(px, 0, 80, 0, 0, 80, 80)
        val bytes = ByteArray(px.size * 2)
        for (i in px.indices) {
            val c = px[i]
            val r = (c shr 16) and 0xFF
            val g = (c shr 8) and 0xFF
            val b = c and 0xFF
            val v = ((r shr 3) shl 11) or ((g shr 2) shl 5) or (b shr 3)
            bytes[2 * i] = (v and 0xFF).toByte()
            bytes[2 * i + 1] = ((v shr 8) and 0xFF).toByte()
        }
        if (ble.request("art_begin", mapOf("w" to 80, "h" to 80), timeoutMs = 3_000) == null) return
        var off = 0
        var sent = 0
        while (off < bytes.size) {
            val n = minOf(200, bytes.size - off)
            val b64 = Base64.encodeToString(bytes.copyOfRange(off, off + n), Base64.NO_WRAP)
            if (!ble.sendNoReply("art_data", mapOf("off" to off, "data" to b64))) return
            off += n
            sent++
            // без ответа стек может переполниться: раз в 8 кусков сливаем очередь
            if (sent % 32 == 0) runCatching { ble.request("ping", timeoutMs = 1_500) }
            delay(5)
        }
        ble.request("art_end", timeoutMs = 3_000)
        if (scaled !== bmp) scaled.recycle()
    }

    private suspend fun runLoop() {
        AppLog.i("HUB", "loop started")
        var lastMediaKey = ""
        var lastMediaAt  = 0L

        while (currentCoroutineContext().isActive) {
            try {
                val today = LocalDate.now().toString()
                if (_state.value.stepsDate != today && _state.value.stepsDate < today) {
                    _state.update { it.copy(stepsDate = today, watchSteps = null, hcSteps = 0) }
                    updateSettings { it.copy(lastStepsDate = today,
                                             lastWatchSteps = 0, lastHcSteps = 0L) }
                    if (ble.conn.value == WatchBle.Conn.Ready) syncAll()
                }

                if (ble.conn.value != WatchBle.Conn.Ready) connectNow()

                val s = settings.value
                val dueSync = System.currentTimeMillis() - state.value.lastSync >
                              s.syncIntervalMin * 60_000L
                if (ble.conn.value == WatchBle.Conn.Ready && dueSync) syncAll()

                // media_state: независимо от sync, каждые 3 с, только при изменении
                if (ble.conn.value == WatchBle.Conn.Ready &&
                    System.currentTimeMillis() - lastMediaAt > 1_000) {
                    val ms = runCatching { media.snapshot() }.getOrNull()
                    if (ms != null) {
                        val key = "${ms.title}|${ms.artist}|${ms.playing}|${ms.vol}|${ms.volMax}"
                        if (key != lastMediaKey) {
                            lastMediaKey = key
                            lastMediaAt  = System.currentTimeMillis()
                            AppLog.i("MEDIA", "send: ${ms.title}/${ms.artist}/${ms.playing}/${ms.vol}/${ms.volMax}")
                            runCatching {
                                val r = ble.request("media_state", mapOf(
                                    "title"   to ms.title.take(60),
                                    "artist"  to ms.artist.take(60),
                                    "playing" to ms.playing,
                                    "vol"     to ms.vol,
                                    "vol_max" to ms.volMax,
                                    "pos"     to ms.position,
                                    "dur"     to ms.duration,
                                ), timeoutMs = 2_000)
                                AppLog.i("MEDIA", "sent ok=${r?.optBoolean("ok")}")
                                runCatching { sendAlbumArt(ms.title, ms.artist) }
                                    .onFailure { AppLog.w("MEDIA", "art send failed " + it) }
                            }
                        } else {
                            lastMediaAt = System.currentTimeMillis()
                        }
                    }
                }
            } catch (e: CancellationException) {
                throw e
            } catch (e: DeadObjectException) {
                AppLog.e("HUB", "BLE binder died, reconnecting", e)
                runCatching { ble.disconnect() }
                _state.update { it.copy(conn = WatchBle.Conn.Disconnected) }
            } catch (e: Exception) {
                if (isDeadBinder(e)) {
                    AppLog.e("HUB", "BLE binder died (wrapped), reconnecting", e)
                    runCatching { ble.disconnect() }
                    _state.update { it.copy(conn = WatchBle.Conn.Disconnected) }
                } else {
                    AppLog.e("HUB", "loop error", e)
                }
            }
            delay(if (ble.conn.value == WatchBle.Conn.Ready) 1_000 else 30_000)
        }
    }


    suspend fun connectNow(scanNew: Boolean = false): Boolean {
        if (scanNew) updateSettings { it.copy(address = null) }
        val ok = ble.connect(settings.value.address)
        if (ok) {
            ble.deviceAddress?.let { a -> updateSettings { it.copy(address = a) } }
            syncAll()
        }
        return ok
    }

    fun forget() {
        ble.forgetDevice()
        updateSettings { it.copy(address = null, lastStepsDate = "") }
        _state.update { it.copy(conn = WatchBle.Conn.Disconnected) }
    }

    // ---------- sync ----------

    @SuppressLint("StaticFieldLeak")
    suspend fun syncAll() = syncMutex.withLock {
        if (ble.conn.value != WatchBle.Conn.Ready) return@withLock
        val t0 = System.currentTimeMillis()
        _state.update { it.copy(syncing = true, lastError = null) }
        try {
            hcWritable = runCatching { hc.status() == HcStatus.Ready }.getOrDefault(false)

            ble.request("ping")?.takeIf { it.optBoolean("ok") }?.let { p ->
                _state.update {
                    it.copy(
                        fw = p.optString("fw"),
                        battery = p.optInt("batt", -1).takeIf { b -> b >= 0 },
                        powerSave = p.optBoolean("ps", it.powerSave)
                    )
                }
            }
            val zone = ZoneId.systemDefault()
            ble.request("time_sync", mapOf(
                "unix" to System.currentTimeMillis() / 1000,
                "tz" to zone.rules.getOffset(java.time.Instant.now()).totalSeconds,
            ))

            ble.request("steps", mapOf("days" to 7))?.takeIf { it.optBoolean("ok") }?.let { r ->
                val days = r.daysList().sortedBy { it.ymd }
                val today = LocalDate.now().toString()

                val s = settings.value
                val carriedWatch = if (s.lastStepsDate == today) s.lastWatchSteps else 0
                val carriedHc    = if (s.lastStepsDate == today) s.lastHcSteps    else 0L

                val watchToday = days.firstOrNull { it.ymd == today }?.steps ?: 0
                val effectiveWatch = maxOf(carriedWatch, watchToday)

                val hcTodayFresh = if (hcWritable)
                    runCatching { hc.readTodaySteps() }.getOrDefault(-1L)
                else -1L
                val hcToday = maxOf(carriedHc, hcTodayFresh.coerceAtLeast(0L))

                val totalToday = maxOf(hcToday, effectiveWatch.toLong())

                // В часы отправляем итог за день (максимум из часов и телефона),
                // а не только телефон: если часы сбросились в течение дня,
                // накопленное значение не должно уменьшиться.
                if (totalToday > watchToday) {
                    AppLog.i("HUB", "push steps to watch: watch=$watchToday total=$totalToday phone=$hcToday")
                    runCatching {
                        ble.request("steps_set", mapOf("steps" to totalToday))?.let { rr ->
                            if (rr.optBoolean("ok")) {
                                _state.update { st -> st.copy(watchSteps = totalToday.toInt()) }
                            }
                        }
                    }.onFailure { AppLog.w("HUB", "steps_set failed: ${it.message}") }
                }

                _state.update { st ->
                    val newDay = st.stepsDate != today && st.stepsDate < today
                    val prevWatch = if (newDay) 0 else (st.watchSteps ?: 0)
                    val prevHc    = if (newDay) 0L else st.hcSteps
                    val week = if (days.isEmpty() || days.none { it.ymd == today }) {
                        (days + DayStepsItem(today, totalToday.toInt()))
                            .sortedBy { it.ymd }
                            .takeLast(7)
                    } else days
                    st.copy(
                        week = week,
                        stepsDate = today,
                        watchSteps = maxOf(prevWatch, effectiveWatch),
                        hcSteps    = maxOf(prevHc,   totalToday),
                    )
                }

                val finalState = _state.value
                updateSettings {
                    it.copy(
                        lastStepsDate  = today,
                        lastWatchSteps = finalState.watchSteps ?: 0,
                        lastHcSteps    = finalState.hcSteps,
                    )
                }

                if (hcWritable) {
                    if (totalToday > 0) {
                        runCatching { hc.writeDailySteps(today, totalToday) }
                            .onFailure { AppLog.e("HC", "write steps $today", it) }
                    }
                    days.filter { it.ymd != today && it.steps > 0 }.forEach { d ->
                        runCatching { hc.writeDailySteps(d.ymd, d.steps.toLong()) }
                            .onFailure { AppLog.e("HC", "write steps ${d.ymd}", it) }
                    }
                } else {
                    AppLog.w("HC", "no write permission, skipping steps write")
                }
            }

            ble.request("alarm_get", timeoutMs = 4_000)?.takeIf { it.optBoolean("ok") }?.let { r ->
                _state.update { it.copy(alarms = r.alarmsList()) }
            }
            _state.update { it.copy(lastSync = System.currentTimeMillis()) }
            AppLog.i("HUB", "sync done")
        } catch (e: CancellationException) {
            throw e
        } catch (e: DeadObjectException) {
            AppLog.e("HUB", "sync failed: BLE binder died", e)
            runCatching { ble.disconnect() }
            _state.update { it.copy(lastError = "BLE binder died") }
        } catch (e: Exception) {
            if (isDeadBinder(e)) {
                AppLog.e("HUB", "sync failed: BLE binder died (wrapped)", e)
                runCatching { ble.disconnect() }
                _state.update { it.copy(lastError = "BLE binder died") }
            } else {
                AppLog.e("HUB", "sync failed", e)
                _state.update { it.copy(lastError = e.message) }
            }
        } finally {
            val left = 900 - (System.currentTimeMillis() - t0)
            if (left > 0) delay(left)
            _state.update { it.copy(syncing = false) }
        }
    }

    /** Refresh Health Connect status + today's total (UI only; background reads need extra permission). */
    suspend fun refreshHealth() {
        val st = runCatching { hc.status() }.getOrDefault(HcStatus.Unavailable)
        val steps = if (st == HcStatus.Ready) runCatching { hc.readTodaySteps() }.getOrDefault(0L) else 0L
        val today = LocalDate.now().toString()
        _state.update { s ->
            val newDay = s.stepsDate != today
            s.copy(
                hcStatus = st,
                hcSteps = if (newDay) steps else maxOf(s.hcSteps, steps),
                stepsDate = today,
            )
        }
    }

    // ---------- commands from UI ----------

    suspend fun command(name: String, extras: Map<String, Any?> = emptyMap()): JSONObject? {
        var reserved = false
        _state.update { st ->
            if (name in st.inFlightCmds) st
            else { reserved = true; st.copy(inFlightCmds = st.inFlightCmds + name) }
        }
        if (!reserved) {
            AppLog.w("HUB", "cmd '$name' already in flight, ignored")
            return null
        }
        try {
            if (ble.conn.value != WatchBle.Conn.Ready && !connectNow()) return null
            return ble.request(name, extras)
        } catch (e: DeadObjectException) {
            AppLog.e("HUB", "command '$name': binder died", e)
            runCatching { ble.disconnect() }
            return null
        } finally {
            _state.update { it.copy(inFlightCmds = it.inFlightCmds - name) }
        }
    }

    // ---------- events from the watch ----------

    private fun onEvent(ev: JSONObject) {
        when (ev.optString("ev")) {
            "step" -> {
                val today = LocalDate.now().toString()
                val total = ev.optInt("total")
                val s = settings.value
                val carried = if (s.lastStepsDate == today) s.lastHcSteps else 0L
                _state.update { st ->
                    val newDay = st.stepsDate != today && st.stepsDate < today
                    val prevW = if (newDay) 0 else (st.watchSteps ?: 0)
                    val w = maxOf(prevW, total)
                    val h = maxOf(carried, if (newDay) w.toLong() else maxOf(st.hcSteps, w.toLong()))
                    st.copy(stepsDate = today, watchSteps = w, hcSteps = h)
                }
                val wNow = _state.value.watchSteps ?: 0
                val hNow = _state.value.hcSteps
                updateSettings { it.copy(
                    lastStepsDate = today,
                    lastWatchSteps = wNow,
                    lastHcSteps = hNow,
                ) }
                if (hcWritable) scope.launch {
                    if (hNow > 0) runCatching { hc.writeDailySteps(today, hNow) }
                }
            }
            "batt" -> {
                val pct = ev.optInt("pct"); val low = ev.optBoolean("low")
                _state.update { it.copy(battery = pct) }
                if (low) Notif.alert(app, 2, "Watch battery low", "T-Watch is at $pct%")
            }
            "alarm" -> AppLog.i("HUB", "alarm fired idx=${ev.optInt("idx")}")
            "media_next"        -> media.next()
            "media_prev"        -> media.prev()
            "media_play_pause"  -> media.togglePlayPause()
            "media_vol_up"      -> media.volumeUp()
            "media_vol_down"    -> media.volumeDown()
            "media_vol_set"     -> media.setVolumePercent(ev.optInt("vol", 50))
            "media_seek"        -> media.seekTo(ev.optLong("pos", 0L))
        }
    }

    // ---------- notification mirroring ----------

    private var lastKey = ""
    private var lastKeyAt = 0L
    private var lastMediaKey = ""

    private val recentMirrors = object : LinkedHashMap<String, Long>(32, 0.75f, true) {
        override fun removeEldestEntry(eldest: MutableMap.MutableEntry<String, Long>?) = size > 32
    }

    fun mirror(pkg: String, appName: String, title: String, body: String) {
        val s = settings.value
        if (!s.mirrorEnabled) { AppLog.i("MIRROR", "disabled"); return }
        if (pkg !in s.allowedPkgs) { AppLog.i("MIRROR", "$pkg not allowed"); return }

        // Защита от совсем уж быстрого дубля одного и того же текста (несколько <10 мс).
        val key = "$pkg|$title|$body"
        val now = System.currentTimeMillis()
        val prev = recentMirrors[key]
        if (prev != null && now - prev < 2_000) return
        recentMirrors[key] = now

        scope.launch {
            if (ble.conn.value != WatchBle.Conn.Ready) {
                AppLog.w("MIRROR", "watch offline, drop $pkg"); return@launch
            }
            val r = ble.request("notify", mapOf(
                "app"   to appName,
                "title" to title.take(40),
                "body"  to body.take(160),
                "pkg"   to pkg,
                "ico"   to Proto.iconKey(pkg),
            ))
            AppLog.i("MIRROR", "sent $pkg ok=${r?.optBoolean("ok")}")
        }
    }

    private fun isDeadBinder(e: Throwable): Boolean {
        var t: Throwable? = e
        var depth = 0
        while (t != null && depth++ < 5) {
            if (t is DeadObjectException || (t.message?.contains("DeadObjectException") == true)) return true
            t = t.cause
        }
        return false
    }
}