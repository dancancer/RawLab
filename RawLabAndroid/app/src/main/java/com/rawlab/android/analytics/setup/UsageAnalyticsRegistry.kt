package com.rawlab.android.analytics.setup

import android.content.Context
import com.rawlab.android.BuildConfig
import com.rawlab.android.analytics.SharedPreferencesUsageConsentStore
import com.rawlab.android.analytics.SharedPreferencesUsageInstallId
import com.rawlab.android.analytics.UsageAnalytics

object UsageAnalyticsRegistry {
    @Volatile private var instance: UsageAnalytics? = null

    fun get(context: Context): UsageAnalytics = instance ?: synchronized(this) {
        instance ?: create(context.applicationContext ?: context).also { instance = it }
    }

    private fun create(context: Context): UsageAnalytics {
        val preferences = context.getSharedPreferences(BuildConfig.USAGE_PREFERENCES, Context.MODE_PRIVATE)
        return UsageAnalytics(
            SharedPreferencesUsageConsentStore(preferences, BuildConfig.USAGE_DEFAULT_ENABLED),
            SharedPreferencesUsageInstallId(preferences),
            UsageTransportFactory.create(context),
        )
    }
}
