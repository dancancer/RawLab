package com.rawlab.android.editor.panels

import com.rawlab.android.R
import org.junit.Assert.assertEquals
import org.junit.Test

// 激活失败提示：凭据库存不下授权码要单独说明原因，其他原因码照旧附在通用提示后。
class AnalogLicenseFeedbackTest {
    @Test fun credentialStoreFailureHasItsOwnMessage() {
        assertEquals(
            AnalogLicenseFailureText(R.string.analog_license_credential_store_unavailable),
            analogLicenseFailureText("credential_store_unavailable"),
        )
    }

    @Test fun otherReasonsKeepTheGenericMessageWithTheReasonCode() {
        assertEquals(AnalogLicenseFailureText(R.string.analog_license_failed, "expired"), analogLicenseFailureText("expired"))
        assertEquals(AnalogLicenseFailureText(R.string.analog_license_failed, "invalid_token"), analogLicenseFailureText(""))
    }
}
