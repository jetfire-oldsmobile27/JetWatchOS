package com.jetfire_oldsmobile.jetwatchapp

import android.app.Application
import com.jetfire_oldsmobile.jetwatchapp.hub.WatchHub
import com.jetfire_oldsmobile.jetwatchapp.log.AppLog
import com.jetfire_oldsmobile.jetwatchapp.service.Notif
import com.jetfire_oldsmobile.jetwatchapp.service.ServiceScheduler
import com.jetfire_oldsmobile.jetwatchapp.service.WatchService

class WatchApp : Application() {
    override fun onCreate() {
        super.onCreate()
        AppLog.init(this)
        Notif.init(this)
        WatchHub.init(this)
        WatchService.start(this)
        ServiceScheduler.schedule(this)
    }
}
