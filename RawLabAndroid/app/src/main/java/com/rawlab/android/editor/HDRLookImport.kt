package com.rawlab.android.editor

import com.rawlab.android.settings.AdjustmentOperationExpiredException
import kotlinx.coroutines.CancellationException

internal suspend fun <T> runHDRLookImport(prepare: suspend () -> T, isCurrent: () -> Boolean,
    settle: (Result<T>) -> Unit) {
    var outcome: Result<T> = Result.failure(CancellationException())
    try {
        val value = prepare()
        outcome = if (isCurrent()) Result.success(value) else Result.failure(AdjustmentOperationExpiredException())
    } catch (error: CancellationException) {
        outcome = Result.failure(error)
        throw error
    } catch (error: Exception) {
        outcome = Result.failure(error)
    } finally {
        settle(outcome)
    }
}
