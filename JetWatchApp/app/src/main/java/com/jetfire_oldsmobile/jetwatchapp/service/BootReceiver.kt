package com.jetfire_oldsmobile.jetwatchapp.service

import android.content.BroadcastReceiver
import android.content.Context
import android.content.Intent
import com.jetfire_oldsmobile.jetwatchapp.log.AppLog

/** Starts the always-on watch service after boot, update, unlock or power events. */
class BootReceiver : BroadcastReceiver() {
    override fun onReceive(ctx: Context, intent: Intent?) {
        AppLog.i("SERVICE", "wake event: ${intent?.action}")
        WatchService.start(ctx)
        ServiceScheduler.schedule(ctx)
    }
}
