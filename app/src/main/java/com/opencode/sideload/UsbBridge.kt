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
import android.util.Log
import org.json.JSONObject
import java.io.File
import java.util.zip.ZipFile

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

        // iPhone exposes several USB configurations (1=PTP, 2=iPod, 3=PTP+usbmux,
        // 4=PTP+usbmux+Ethernet). The usbmux interface (vendor 255 / sub 254 /
        // proto 2) exists only in 3 and 4, but the default active one is PTP, so
        // claiming the usbmux interface fails with ENOENT. Switch to the lowest
        // configuration that contains it before claiming anything.
        try {
            var muxConfig: android.hardware.usb.UsbConfiguration? = null
            for (ci in 0 until device.configurationCount) {
                val cfg = device.getConfiguration(ci)
                val hasMux = (0 until cfg.interfaceCount).any { ii ->
                    val itf = cfg.getInterface(ii)
                    itf.interfaceClass == UsbConstants.USB_CLASS_VENDOR_SPEC &&
                        itf.interfaceSubclass == 254 && itf.interfaceProtocol == 2
                }
                if (hasMux && (muxConfig == null || cfg.id < muxConfig.id)) muxConfig = cfg
            }
            if (muxConfig != null) {
                val ok = conn.setConfiguration(muxConfig)
                Log.d(TAG, "setConfiguration(id=${muxConfig.id}) -> $ok")
            } else {
                Log.w(TAG, "no configuration with usbmux interface found; keeping active one")
            }
        } catch (e: Exception) {
            Log.w(TAG, "setConfiguration failed: ${e.message}")
        }

        data class Candidate(
            val iface: UsbInterface,
            val epIn: UsbEndpoint,
            val epOut: UsbEndpoint,
            val score: Int
        )
        val candidates = mutableListOf<Candidate>()

        for (i in 0 until device.interfaceCount) {
            val iface = device.getInterface(i)
            Log.d(
                TAG,
                "iface[$i] id=${iface.id} class=${iface.interfaceClass} " +
                    "sub=${iface.interfaceSubclass} proto=${iface.interfaceProtocol} " +
                    "eps=${iface.endpointCount} alt=${iface.alternateSetting}"
            )
            var inEp: UsbEndpoint? = null
            var outEp: UsbEndpoint? = null
            for (j in 0 until iface.endpointCount) {
                val ep = iface.getEndpoint(j)
                Log.d(TAG, "  ep[$j] addr=0x%02X".format(ep.address) +
                    " dir=${ep.direction} type=${ep.type} max=${ep.maxPacketSize}")
                if (ep.type != UsbConstants.USB_ENDPOINT_XFER_BULK) continue
                if (ep.direction == UsbConstants.USB_DIR_IN) inEp = ep else outEp = ep
            }
            if (inEp != null && outEp != null) {
                // Prefer Apple usbmux: vendor-specific(255) / subclass 254 / proto 2.
                val score = when {
                    iface.interfaceClass == UsbConstants.USB_CLASS_VENDOR_SPEC &&
                        iface.interfaceSubclass == 254 && iface.interfaceProtocol == 2 -> 100
                    iface.interfaceClass == UsbConstants.USB_CLASS_VENDOR_SPEC -> 10
                    else -> 1
                }
                candidates.add(Candidate(iface, inEp, outEp, score))
            }
        }
        candidates.sortByDescending { it.score }

        var lastError: String? = null
        val ordered = candidates.filter { it.score >= 10 } + candidates.filter { it.score < 10 }
        for (c in ordered) {
            // claimInterface(..., force=true) detaches a bound kernel driver for us.
            Log.d(TAG, "try iface=${c.iface.id} class=${c.iface.interfaceClass} sub=${c.iface.interfaceSubclass} proto=${c.iface.interfaceProtocol} score=${c.score} alt=${c.iface.alternateSetting} claim(force=true)")
            val javaClaimed = conn.claimInterface(c.iface, true)
            if (javaClaimed) {
                Log.d(TAG, "claimInterface OK iface=${c.iface.id}")
            } else {
                lastError = "claimInterface failed for iface=${c.iface.id} (class=${c.iface.interfaceClass})"
                Log.w(TAG, lastError + " (will try native ioctl claim)")
                // For the preferred Apple usbmux interface, still try native-side
                // detach+claim via usbdevfs ioctl. Do NOT fall back to PTP.
                if (c.score < 100) continue
            }
            val result = NativeBridge.nativeConnect(
                conn.fileDescriptor,
                c.iface.id,
                c.epIn.address,
                c.epOut.address,
                c.epIn.maxPacketSize,
                device.vendorId,
                device.productId
            )
            val ok = try { JSONObject(result).optBoolean("ok", false) } catch (_: Exception) { false }
            if (ok) return result

            // Root fallback: chmod the device node and open it directly via usbdevfs.
            val rootResult = tryRootConnect(device, c.iface.id, c.epIn.address, c.epOut.address, c.epIn.maxPacketSize)
            if (rootResult != null) return rootResult
            return result
        }

        throw IllegalStateException(
            lastError ?: "No interface with bulk IN/OUT endpoints (unsupported or wrong mode)"
        )
    }

    private fun tryRootConnect(
        device: UsbDevice,
        iface: Int,
        epIn: Int,
        epOut: Int,
        packetSize: Int
    ): String? {
        val devPath = device.deviceName ?: return null
        return try {
            // First try: chmod node and open directly (may fail under SELinux).
            val p = ProcessBuilder("su", "-c", "chmod 666 $devPath")
                .redirectErrorStream(true)
                .start()
            val out = p.inputStream.bufferedReader().readText()
            val rc = p.waitFor()
            Log.d(TAG, "root chmod rc=$rc out=$out path=$devPath")
            if (rc == 0) {
                val r = NativeBridge.nativeConnectPath(
                    devPath, iface, epIn, epOut, packetSize, device.vendorId, device.productId
                )
                Log.d(TAG, "root nativeConnectPath: $r")
                val ok = try { JSONObject(r).optBoolean("ok", false) } catch (_: Exception) { false }
                if (ok) return r
            }

            // Second try: run our own bionic usbmuxd-relay daemon via su.
            val helper = File(context.cacheDir, "usbhelper_exec")
            if (!helper.exists()) {
                try {
                    ZipFile(context.applicationInfo.sourceDir).use { zip ->
                        val entry = zip.getEntry("lib/arm64-v8a/libusbhelper_exec.so")
                            ?: zip.getEntry("lib/arm64/libusbhelper_exec.so")
                        if (entry != null) {
                            zip.getInputStream(entry).use { inp ->
                                helper.outputStream().use { outS -> inp.copyTo(outS) }
                            }
                            helper.setExecutable(true)
                        }
                    }
                } catch (e: Exception) {
                    Log.w(TAG, "extract helper failed: ${e.message}")
                }
            }
            if (!helper.exists()) {
                Log.w(TAG, "helper not found after extract: ${helper.absolutePath}")
                return null
            }
            val sock = File(context.cacheDir, "usbmuxd.sock").absolutePath
            val log = File(context.cacheDir, "usbmuxd_relay.log").absolutePath
            val tmp = "/data/local/tmp/usbhelper_exec"
            // Kill old helper, copy new one, start daemon in background.
            val cmd = "killall usbhelper_exec 2>/dev/null; rm -f $sock /data/local/tmp/usbhelper.out; cp ${helper.absolutePath} $tmp && chmod 755 $tmp && " +
                "nohup $tmp $devPath $iface $epIn $epOut $sock $log >/data/local/tmp/usbhelper.out 2>&1 & echo STARTED"
            val p2 = ProcessBuilder("su", "-c", cmd)
                .redirectErrorStream(true)
                .start()
            val out2 = p2.inputStream.bufferedReader().readText().trim()
            val rc2 = p2.waitFor()
            Log.d(TAG, "root helper start rc=$rc2 out=$out2")

            // Wait for socket to appear.
            var ready = false
            for (i in 0 until 20) {
                Thread.sleep(250)
                val outNow = try { File("/data/local/tmp/usbhelper.out").readText().trim() } catch (_: Exception) { "" }
                if (outNow.contains("\"status\":\"listening\"")) { ready = true; break }
                if (outNow.contains("\"error\"")) { break } // daemon failed
            }
            val helperOut = try { File("/data/local/tmp/usbhelper.out").readText().trim() } catch (_: Exception) { "" }
            ready = ready || helperOut.contains("\"status\":\"listening\"")
            val detail = JSONObject().apply {
                put("ok", ready)
                put("transport", "root-usbmuxd-relay")
                put("socket", sock)
                put("helper", helperOut)
                put("dev", devPath)
                put("iface", iface)
                put("ep_in", "0x%02X".format(epIn))
                put("ep_out", "0x%02X".format(epOut))
            }
            Log.d(TAG, "relay ready=$ready helperOut=$helperOut")
            detail.toString()
        } catch (e: Exception) {
            Log.w(TAG, "root fallback failed: ${e.message}")
            null
        }
    }

    fun startRootUsbmuxd(): String {
        val helper = File(context.cacheDir, "usbmuxd_exec")
        if (!helper.exists()) {
            try {
                ZipFile(context.applicationInfo.sourceDir).use { zip ->
                    val entry = zip.getEntry("lib/arm64-v8a/libusbmuxd_exec.so")
                        ?: zip.getEntry("lib/arm64/libusbmuxd_exec.so")
                    if (entry != null) {
                        zip.getInputStream(entry).use { inp ->
                            helper.outputStream().use { outS -> inp.copyTo(outS) }
                        }
                        helper.setExecutable(true)
                    }
                }
            } catch (e: Exception) {
                return "{\"ok\":false,\"detail\":\"extract usbmuxd failed: ${e.message}\"}"
            }
        }
        if (!helper.exists()) {
            return "{\"ok\":false,\"detail\":\"usbmuxd binary not bundled (libusbmuxd_exec.so). Run CI workflow build-usbmuxd and put binary into app/src/main/jniLibs/arm64-v8a/\"}"
        }
        val sock = File(context.cacheDir, "usbmuxd.sock").absolutePath
        val out = File(context.cacheDir, "usbmuxd.out").absolutePath
        val cmd = "killall usbmuxd_exec 2>/dev/null; rm -f $sock /data/local/tmp/usbmuxd.pid; cp ${helper.absolutePath} /data/local/tmp/usbmuxd_exec && chmod 755 /data/local/tmp/usbmuxd_exec && nohup /data/local/tmp/usbmuxd_exec -S $sock -P /data/local/tmp/usbmuxd.pid -v >/data/local/tmp/usbmuxd.out 2>&1 & echo STARTED"
        return try {
            val p = ProcessBuilder("su", "-c", cmd).redirectErrorStream(true).start()
            val text = p.inputStream.bufferedReader().readText().trim()
            val rc = p.waitFor()
            var ready = false
            for (i in 0 until 20) {
                Thread.sleep(250)
                if (File(sock).exists()) { ready = true; break }
            }
            val tail = try {
                val lp = ProcessBuilder("su", "-c", "tail -20 /data/local/tmp/usbmuxd.out 2>&1").redirectErrorStream(true).start()
                lp.inputStream.bufferedReader().readText().trim().take(1200)
            } catch (_: Exception) { "" }
            "{\"ok\":$ready,\"socket\":\"$sock\",\"rc\":$rc,\"start\":\"$text\",\"log\":${org.json.JSONObject.quote(tail)}}"
        } catch (e: Exception) {
            "{\"ok\":false,\"detail\":\"su failed: ${e.message}\"}"
        }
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
        private const val TAG = "UsbBridge"
        private const val ACTION_PERMISSION = "com.opencode.sideload.USB_PERMISSION"
        private const val APPLE_VID = 0x05AC
    }
}
