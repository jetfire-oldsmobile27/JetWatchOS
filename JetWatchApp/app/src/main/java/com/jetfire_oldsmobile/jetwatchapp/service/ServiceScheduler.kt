package com.jetfire_oldsmobile.jetwatchapp.service

import android.app.job.JobInfo
import android.app.job.JobParameters
import android.app.job.JobScheduler
import android.app.job.JobService
import android.content.ComponentName
import android.content.Context
import android.os.Build
import com.jetfire_oldsmobile.jetwatchapp.log.AppLog

/** Periodic restart hint; Android coalesces it, so also use BootReceiver/WakeReceiver. */
object ServiceScheduler {
    private const val JOB_ID = 7341

    fun schedule(ctx: Context) {
        runCatching {
            val js = ctx.getSystemService(JobScheduler::class.java) ?: return
            val comp = ComponentName(ctx, RestartJobService::class.java)
            val job = JobInfo.Builder(JOB_ID, comp)
                .setPeriodic(15 * 60_000L)
                .setPersisted(true)
                .setRequiredNetworkType(JobInfo.NETWORK_TYPE_NONE)
                .build()
            js.schedule(job)
        }.onFailure { AppLog.w("SERVICE", "schedule failed: ${it.message}") }
    }
}

class RestartJobService : JobService() {
    override fun onStartJob(params: JobParameters?): Boolean {
        AppLog.i("SERVICE", "job tick")
        WatchService.start(this)
        jobFinished(params, false)
        return true
    }

    override fun onStopJob(params: JobParameters?): Boolean = true
}
