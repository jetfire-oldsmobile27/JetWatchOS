package com.jetfire_oldsmobile.jetwatchapp.service

import android.app.Service
import android.content.Context
import android.content.Intent
import android.os.IBinder
import com.jetfire_oldsmobile.jetwatchapp.hub.WatchHub
import com.jetfire_oldsmobile.jetwatchapp.log.AppLog

/**
 * Обычный (не foreground) сервис связи с часами.
 *
 * Приложение всегда запускает его при старте. Android может убить процесс в фоне —
 * тогда сервис поднимается снова через BootReceiver/JobScheduler/WakeReceiver.
 * Уведомление в шторке больше не показывается.
 */
class WatchService : Service() {
    override fun onBind(intent: Intent?): IBinder? = null

    override fun onStartCommand(intent: Intent?, flags: Int, startId: Int): Int {
        AppLog.i("SERVICE", "start")
        WatchHub.startLoop()
        ServiceScheduler.schedule(this)
        return START_STICKY
    }

    override fun onDestroy() {
        AppLog.i("SERVICE", "stopped, scheduling restart")
        WatchHub.stopLoop()
        ServiceScheduler.schedule(this)
        super.onDestroy()
    }

    override fun onTaskRemoved(rootIntent: Intent?) {
        AppLog.i("SERVICE", "task removed, scheduling restart")
        ServiceScheduler.schedule(this)
        super.onTaskRemoved(rootIntent)
    }

    companion object {
        fun start(ctx: Context) {
            runCatching { ctx.startService(Intent(ctx, WatchService::class.java)) }
                .onFailure { AppLog.w("SERVICE", "start failed: ${it.message}") }
            ServiceScheduler.schedule(ctx)
        }

        fun stop(ctx: Context) {
            ctx.stopService(Intent(ctx, WatchService::class.java))
        }
    }
}
