package com.rawlab.android.adjustments

enum class AdjustmentTransferNotice(val fieldId: String?, val fixtureId: String) {
    IGNORED_RAW_DENOISE(AdjustmentField.RAW_DENOISE.id, "ignored_raw_denoise"),
    IGNORED_POST_RGB_DENOISE(AdjustmentField.POST_RGB_DENOISE.id, "ignored_post_rgb_denoise"),
    IGNORED_RELATIVE_WHITE_BALANCE(AdjustmentField.WHITE_BALANCE_MODE.id, "ignored_relative_white_balance"),
    RETAINED_TARGET_PROCESSING_VERSION(null, "retained_target_processing_version"),
}

fun effectiveTransferNotices(targets: List<PreparedAdjustmentTransfer.Target>,
    outcomes: List<AdjustmentOutcome>): List<AdjustmentTransferNotice> =
    targets.filter { target -> target.error == null && outcomes.any {
        it.targetID == target.id && it.status in setOf(AdjustmentStatus.APPLIED, AdjustmentStatus.UNCHANGED) } }
        .flatMap { it.notices }.distinct()
