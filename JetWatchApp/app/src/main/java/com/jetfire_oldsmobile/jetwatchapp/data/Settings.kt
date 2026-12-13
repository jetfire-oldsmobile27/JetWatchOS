package com.jetfire_oldsmobile.jetwatchapp.data

import android.content.Context

private val DEFAULT_PKGS = setOf(
    "ru.yandex.music",
    "com.spotify.music",
    "com.google.android.youtube",
    "org.telegram.messenger",
    "org.telegram.messenger.web",
    "com.whatsapp",
    "com.whatsapp.w4b",
)

data class Settings(
    val address: String? = null,
    val goal: Int = 10_000,
    val syncIntervalMin: Int = 15,
    val mirrorEnabled: Boolean = true,
    val allowedPkgs: Set<String> = DEFAULT_PKGS,
    val brightness: Int = 128,
    val timeoutS: Int = 15,
    val lastWatchSteps: Int = 0,
    val lastHcSteps: Long = 0L,
    val lastStepsDate: String = "",
)

class SettingsStore(ctx: Context) {
    private val sp = ctx.getSharedPreferences("settings", Context.MODE_PRIVATE)

    fun load() = Settings(
        address = sp.getString("address", null),
        goal = sp.getInt("goal", 10_000),
        syncIntervalMin = sp.getInt("interval", 15),
        mirrorEnabled = sp.getBoolean("mirror", true),
        // Если ключ ещё не сохранён в SP — берём дефолтный набор.
        // Как только пользователь тронет AppsScreen, список сохранится явно.
        allowedPkgs = sp.getStringSet("pkgs", null) ?: DEFAULT_PKGS,
        brightness = sp.getInt("brightness", 128),
        timeoutS = sp.getInt("timeout", 15),
        lastWatchSteps = sp.getInt("lastWatchSteps", 0),
        lastHcSteps = sp.getLong("lastHcSteps", 0L),
        lastStepsDate = sp.getString("lastStepsDate", "") ?: "",
    )

    fun save(s: Settings) = sp.edit()
        .putString("address", s.address).putInt("goal", s.goal).putInt("interval", s.syncIntervalMin)
        .putBoolean("mirror", s.mirrorEnabled).putStringSet("pkgs", s.allowedPkgs.toSet())
        .putInt("brightness", s.brightness).putInt("timeout", s.timeoutS)
        .putInt("lastWatchSteps", s.lastWatchSteps)
        .putLong("lastHcSteps", s.lastHcSteps)
        .putString("lastStepsDate", s.lastStepsDate)
        .apply()
}