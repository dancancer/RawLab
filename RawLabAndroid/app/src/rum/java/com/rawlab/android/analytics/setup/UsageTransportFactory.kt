package com.rawlab.android.analytics.setup

import android.content.Context
import com.rawlab.android.BuildConfig
import com.rawlab.android.analytics.UsageAnalyticsTransport
import com.rawlab.android.analytics.rum.AlibabaRumSDKClient
import com.rawlab.android.analytics.rum.RumConfiguration
import com.rawlab.android.analytics.rum.RumUsageAnalyticsTransport

internal object UsageTransportFactory {
    fun create(context: Context): UsageAnalyticsTransport = rum(context, BuildConfig.RUM_ENVIRONMENT)

    fun rum(context: Context, environment: String, validationRun: String? = null) = RumUsageAnalyticsTransport(
        context = context,
        configuration = RumConfiguration.PRODUCTION,
        sdk = AlibabaRumSDKClient(environment, BuildConfig.VERSION_NAME),
        validationRun = validationRun,
    )
}
