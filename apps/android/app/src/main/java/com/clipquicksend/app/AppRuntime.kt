package com.clipquicksend.app

import android.content.Context
import com.clipquicksend.app.transfer.TransferController

/**
 * Process-wide owner of the single [TransferController] shared between
 * MainActivity and BackgroundReceiveService so we never open duplicate
 * WebSocket connections or race on transfer state.
 */
object AppRuntime {
    @Volatile
    private var controller: TransferController? = null
    private val lock = Any()

    fun getController(context: Context): TransferController {
        controller?.let { return it }
        synchronized(lock) {
            controller?.let { return it }
            return TransferController(context.applicationContext).also { controller = it }
        }
    }

    fun destroyIfIdle() {
        synchronized(lock) {
            val cur = controller ?: return
            if (!cur.isBackgroundReceiveActive()) {
                cur.destroy()
                controller = null
            }
        }
    }
}
