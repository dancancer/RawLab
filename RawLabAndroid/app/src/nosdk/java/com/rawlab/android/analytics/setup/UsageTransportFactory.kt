package com.rawlab.android.analytics.setup

import android.content.Context
import com.rawlab.android.analytics.UnavailableUsageTransport
import com.rawlab.android.analytics.UsageAnalyticsTransport

internal object UsageTransportFactory {
    @Suppress("UNUSED_PARAMETER")
    fun create(context: Context): UsageAnalyticsTransport = UnavailableUsageTransport
}
