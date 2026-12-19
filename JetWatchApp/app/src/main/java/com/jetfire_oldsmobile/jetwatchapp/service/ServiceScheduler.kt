package com.jetfire_oldsmobile.jetwatchapp.service

import android.app.job.JobInfo
import android.app.job.JobParameters
import android.app.job.JobScheduler
import android.app.job.JobService
import android.content.ComponentName
import android.content.Context
import android.os.SystemClock
import com.jetfire_oldsmobile.jetwatchapp.log.AppLog

/** Periodic restart hint; Android coalesces it, so also use BootReceiver/WakeReceiver. */
object ServiceScheduler {
    private const val JOB_ID = 7341
    private const val MIN_SCHEDULE_INTERVAL_MS = 60_000L
    private var lastScheduleAt = 0L

    /**
     * Idempotent. Android throws "schedule()/enqueue() called more than 250
     * times in the past 60000 ms" if every service start/destroy enqueues a
     * fresh job.  Keep one pending job and never schedule during its own run.
     */
    @Synchronized
    fun schedule(ctx: Context) {
        if (RestartJobService.isRunning) return
        val now = SystemClock.elapsedRealtime()
        if (lastScheduleAt != 0L && now - lastScheduleAt < MIN_SCHEDULE_INTERVAL_MS) return
        lastScheduleAt = now
        runCatching {
            val js = ctx.getSystemService(JobScheduler::class.java) ?: return
            if (js.getPendingJob(JOB_ID) != null) return
            val comp = ComponentName(ctx, RestartJobService::class.java)
            val job = JobInfo.Builder(JOB_ID, comp)
                .setPeriodic(15 * 60_000L)
                .setPersisted(true)
                .setRequiredNetworkType(JobInfo.NETWORK_TYPE_NONE)
                .build()
            val rc = js.schedule(job)
            if (rc != JobScheduler.RESULT_SUCCESS) AppLog.w("SERVICE", "schedule rejected: $rc")
        }.onFailure { AppLog.w("SERVICE", "schedule failed: ${it.message}") }
    }
}

class RestartJobService : JobService() {
    override fun onStartJob(params: JobParameters?): Boolean {
        isRunning = true
        AppLog.i("SERVICE", "job tick")
        WatchService.start(this)
        jobFinished(params, false)
        isRunning = false
        return true
    }

    override fun onStopJob(params: JobParameters?): Boolean {
        isRunning = false
        return true
    }

    companion object {
        @Volatile
        var isRunning = false
    }
}
