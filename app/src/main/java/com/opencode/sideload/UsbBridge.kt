package com.opencode.sideload

import android.app.PendingIntent
import android.content.BroadcastReceiver
import android.content.Context
import android.content.Intent
import android.content.IntentFilter
import android.hardware.usb.UsbConstants
import android.hardware.usb.UsbDevice
import android.hardware.usb.UsbEndpoint
import android.hardware.usb.UsbInterface
import android.hardware.usb.UsbManager
import android.os.Build

/**
 * Standard Android USB host path: the app asks the user for permission, then
 * opens UsbDeviceConnection and hands the raw fd + bulk endpoints to native
 * code via JNI. No root, no external daemon, no Runtime.exec("sh").
 */
class UsbBridge(private val context: Context) {
    private val manager = context.getSystemService(Context.USB_SERVICE) as UsbManager
    private var connection: android.hardware.usb.UsbDeviceConnection? = null
    private var onPermission: ((Boolean) -> Unit)? = null
    private var receiverRegistered = false

    private val receiver = object : BroadcastReceiver() {
        override fun onReceive(ctx: Context, intent: Intent) {
            if (ACTION_PERMISSION != intent.action) return
            val device = intent.getParcelableExtra<UsbDevice>(UsbManager.EXTRA_DEVICE)
            val granted = intent.getBooleanExtra(UsbManager.EXTRA_PERMISSION_GRANTED, false)
            unregister()
            onPermission?.invoke(granted && device != null)
            onPermission = null
        }
    }

    fun findAppleDevice(): UsbDevice? =
        manager.deviceList.values.firstOrNull { it.vendorId == APPLE_VID }

    fun hasPermission(device: UsbDevice): Boolean = manager.hasPermission(device)

    fun requestPermission(device: UsbDevice, callback: (Boolean) -> Unit) {
        onPermission = callback
        val flags = if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.S) {
            PendingIntent.FLAG_UPDATE_CURRENT or PendingIntent.FLAG_MUTABLE
        } else {
            PendingIntent.FLAG_UPDATE_CURRENT
        }
        val intent = PendingIntent.getBroadcast(
            context, 0, Intent(ACTION_PERMISSION), flags
        )
        if (!receiverRegistered) {
            context.registerReceiver(receiver, IntentFilter(ACTION_PERMISSION))
            receiverRegistered = true
        }
        manager.requestPermission(device, intent)
    }

    /**
     * Opens the device, claims the Apple vendor-specific interface with bulk
     * IN/OUT endpoints, and passes the fd to the native bridge.
     */
    fun connect(device: UsbDevice): String {
        connection?.close()
        val conn = manager.openDevice(device)
            ?: throw IllegalStateException("UsbManager.openDevice returned null")
        connection = conn

        var chosen: UsbInterface? = null
        var bulkIn: UsbEndpoint? = null
        var bulkOut: UsbEndpoint? = null

        for (i in 0 until device.interfaceCount) {
            val iface = device.getInterface(i)
            if (iface.interfaceClass != UsbConstants.USB_CLASS_VENDOR_SPEC) continue
            var inEp: UsbEndpoint? = null
            var outEp: UsbEndpoint? = null
            for (j in 0 until iface.endpointCount) {
                val ep = iface.getEndpoint(j)
                if (ep.type != UsbConstants.USB_ENDPOINT_XFER_BULK) continue
                if (ep.direction == UsbConstants.USB_DIR_IN) inEp = ep else outEp = ep
            }
            if (inEp != null && outEp != null) {
                chosen = iface
                bulkIn = inEp
                bulkOut = outEp
                break
            }
        }

        val iface = chosen ?: throw IllegalStateException(
            "No Apple vendor interface with bulk IN/OUT endpoints (unsupported or wrong mode)"
        )
        val epIn = bulkIn ?: throw IllegalStateException("No bulk IN endpoint")
        val epOut = bulkOut ?: throw IllegalStateException("No bulk OUT endpoint")

        if (!conn.claimInterface(iface, true)) {
            throw IllegalStateException("claimInterface failed")
        }

        return NativeBridge.nativeConnect(
            conn.fileDescriptor,
            iface.id,
            epIn.address,
            epOut.address,
            epIn.maxPacketSize,
            device.vendorId,
            device.productId
        )
    }

    fun close() {
        connection?.close()
        connection = null
        unregister()
    }

    private fun unregister() {
        if (receiverRegistered) {
            context.unregisterReceiver(receiver)
            receiverRegistered = false
        }
    }

    companion object {
        private const val ACTION_PERMISSION = "com.opencode.sideload.USB_PERMISSION"
        private const val APPLE_VID = 0x05AC
    }
}
