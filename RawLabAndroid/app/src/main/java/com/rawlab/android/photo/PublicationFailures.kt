package com.rawlab.android.photo

import java.io.IOException

class BatchGlobalFailure(message: String, cause: Throwable? = null) : IOException(message, cause)
class BatchPublicationUncertain(message: String, cause: Throwable? = null) : IOException(message, cause)
