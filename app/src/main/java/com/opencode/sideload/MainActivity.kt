package com.opencode.sideload

import android.net.Uri
import android.os.Bundle
import android.util.Log
import androidx.activity.ComponentActivity
import androidx.activity.compose.rememberLauncherForActivityResult
import androidx.activity.compose.setContent
import androidx.activity.result.contract.ActivityResultContracts
import androidx.compose.foundation.layout.Arrangement
import androidx.compose.foundation.layout.Column
import androidx.compose.foundation.layout.ExperimentalLayoutApi
import androidx.compose.foundation.layout.FlowRow
import androidx.compose.foundation.layout.Row
import androidx.compose.foundation.layout.Spacer
import androidx.compose.foundation.layout.fillMaxSize
import androidx.compose.foundation.layout.fillMaxWidth
import androidx.compose.foundation.layout.height
import androidx.compose.foundation.layout.padding
import androidx.compose.foundation.rememberScrollState
import androidx.compose.foundation.text.KeyboardOptions
import androidx.compose.foundation.verticalScroll
import androidx.compose.material3.AlertDialog
import androidx.compose.material3.Button
import androidx.compose.material3.Card
import androidx.compose.material3.CircularProgressIndicator
import androidx.compose.material3.ExperimentalMaterial3Api
import androidx.compose.material3.MaterialTheme
import androidx.compose.material3.OutlinedTextField
import androidx.compose.material3.Scaffold
import androidx.compose.material3.Text
import androidx.compose.material3.TextButton
import androidx.compose.material3.TopAppBar
import androidx.compose.runtime.Composable
import androidx.compose.runtime.DisposableEffect
import androidx.compose.runtime.getValue
import androidx.compose.runtime.mutableStateOf
import androidx.compose.runtime.remember
import androidx.compose.runtime.rememberCoroutineScope
import androidx.compose.runtime.setValue
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.text.input.KeyboardType
import androidx.compose.ui.text.input.PasswordVisualTransformation
import androidx.compose.ui.unit.dp
import kotlinx.coroutines.Dispatchers
import kotlinx.coroutines.launch
import kotlinx.coroutines.withContext
import org.json.JSONObject
import java.io.File

private const val TAG = "SideloadUI"

class MainActivity : ComponentActivity() {
    override fun onCreate(savedInstanceState: Bundle?) {
        super.onCreate(savedInstanceState)
        setContent { SideloadScreen(this) }
    }
}

private class UiState {
    var ipaPath by mutableStateOf("")
    var email by mutableStateOf("")
    var password by mutableStateOf("")
    var anisetteUrl by mutableStateOf("https://mac-ani.jkcoxson.com")
    var log by mutableStateOf(listOf<String>())
    var busy by mutableStateOf(false)
    var needs2fa by mutableStateOf(false)
    var code by mutableStateOf("")
    var status by mutableStateOf("not started")

    fun add(line: String) {
        Log.d(TAG, line)
        log = (log + line).takeLast(200)
    }
}

private fun readable(raw: String): String = try {
    val o = JSONObject(raw)
    val sb = StringBuilder()
    o.keys().forEach { key ->
        if (sb.isNotEmpty()) sb.append('\n')
        sb.append(key).append(": ").append(o.get(key))
    }
    sb.toString()
} catch (_: Exception) {
    raw
}

@OptIn(ExperimentalMaterial3Api::class)
@Composable
private fun SideloadScreen(activity: MainActivity) {
    val s = remember { UiState() }
    val scope = rememberCoroutineScope()
    val scroll = rememberScrollState()
    val usb = remember { UsbBridge(activity) }
    DisposableEffect(Unit) {
        onDispose { usb.close() }
    }

    val pickIpa = rememberLauncherForActivityResult(ActivityResultContracts.OpenDocument()) { uri: Uri? ->
        if (uri == null) return@rememberLauncherForActivityResult
        try {
            val out = File(activity.cacheDir, "incoming.ipa")
            activity.contentResolver.openInputStream(uri)?.use { input ->
                out.outputStream().use { input.copyTo(it) }
            }
            s.ipaPath = out.absolutePath
            s.add("IPA cached: ${out.length()} bytes @ ${out.absolutePath}")
        } catch (e: Exception) {
            s.add("IPA copy failed: ${e.message}")
        }
    }

    fun run(label: String, block: suspend () -> String) {
        s.busy = true
        scope.launch {
            val result = withContext(Dispatchers.IO) {
                try {
                    block()
                } catch (e: Exception) {
                    "{\"error\":\"${e.message}\"}"
                }
            }
            s.add("[$label] ${readable(result)}")
            s.busy = false
        }
    }

    Scaffold(topBar = { TopAppBar(title = { Text("IPA Sideloader (native)") }) }) { pad ->
        Column(
            Modifier
                .padding(pad)
                .padding(16.dp)
                .fillMaxSize()
                .verticalScroll(scroll),
            verticalArrangement = Arrangement.spacedBy(12.dp)
        ) {
            Card(Modifier.fillMaxWidth()) {
                Column(Modifier.padding(16.dp)) {
                    Text("1. IPA (SAF → cacheDir)", style = MaterialTheme.typography.titleMedium)
                    Text(if (s.ipaPath.isEmpty()) "no file" else s.ipaPath)
                    Spacer(Modifier.height(8.dp))
                    Button(onClick = { pickIpa.launch(arrayOf("application/octet-stream", "*/*")) }) {
                        Text("Choose .ipa")
                    }
                }
            }

            Card(Modifier.fillMaxWidth()) {
                Column(Modifier.padding(16.dp)) {
                    Text("2. Apple ID + Anisette", style = MaterialTheme.typography.titleMedium)
                    OutlinedTextField(s.email, { s.email = it }, label = { Text("Apple ID") }, modifier = Modifier.fillMaxWidth(), singleLine = true)
                    OutlinedTextField(
                        s.password, { s.password = it }, label = { Text("Password") },
                        modifier = Modifier.fillMaxWidth(), singleLine = true,
                        visualTransformation = PasswordVisualTransformation(),
                        keyboardOptions = KeyboardOptions(keyboardType = KeyboardType.Password)
                    )
                    OutlinedTextField(s.anisetteUrl, { s.anisetteUrl = it }, label = { Text("Anisette v3 URL") }, modifier = Modifier.fillMaxWidth(), singleLine = true)
                    Spacer(Modifier.height(8.dp))
                    Row(horizontalArrangement = Arrangement.spacedBy(8.dp)) {
                        Button(onClick = { run("anisette") { NativeBridge.nativeAnisette(s.anisetteUrl) } }, enabled = !s.busy) {
                            Text("Test anisette")
                        }
                        Button(onClick = {
                            run("login") {
                                val anisette = AnisetteProvider.headers()
                                s.add("anisette: ${JSONObject(anisette).length()} headers from ani.sidestore.io")
                                val r = NativeBridge.nativeLoginStart(s.email, s.password, anisette)
                                try {
                                    val state = JSONObject(r).optString("state")
                                    if (state.contains("2FA") || state.contains("NeedsLogin")) {
                                        s.needs2fa = true
                                    }
                                } catch (_: Exception) {}
                                r
                            }
                        }, enabled = !s.busy) { Text("Sign in") }
                    }
                }
            }

            Card(Modifier.fillMaxWidth()) {
                Column(Modifier.padding(16.dp)) {
                    Text("3. iPhone over USB (UsbManager permission)", style = MaterialTheme.typography.titleMedium)
                    Text("status: ${s.status}")
                    Spacer(Modifier.height(8.dp))
                    @OptIn(ExperimentalLayoutApi::class)
                    FlowRow(horizontalArrangement = Arrangement.spacedBy(8.dp), verticalArrangement = Arrangement.spacedBy(8.dp)) {
                        Button(onClick = {
                            val device = usb.findAppleDevice()
                            if (device == null) {
                                s.add("USB: no Apple device (VID 0x05AC). Check OTG / unlock iPhone.")
                            } else if (usb.hasPermission(device)) {
                                s.add("USB: permission already granted, connecting")
                                run("usb") { usb.connect(device) }
                            } else {
                                s.add("USB: requesting permission for ${device.productName}")
                                usb.requestPermission(device) { granted ->
                                    if (granted) {
                                        s.add("USB: permission granted")
                                        run("usb") { usb.connect(device) }
                                    } else {
                                        s.add("USB: permission denied")
                                    }
                                }
                            }
                        }, enabled = !s.busy) { Text("Connect (USB)") }
                        Button(onClick = {
                            val sock = File(activity.cacheDir, "usbmuxd_inapp.sock").absolutePath
                            run("pair") { NativeBridge.nativePair(sock) }
                        }, enabled = !s.busy) { Text("Pair (in-app mux)") }
                        Button(onClick = {
                            run("usbmuxd") {
                                // Release app USB claim so root usbmuxd can access the device.
                                usb.close()
                                val r = usb.startRootUsbmuxd()
                                s.add("usbmuxd: $r")
                                val sock = File(activity.cacheDir, "usbmuxd.sock").absolutePath
                                NativeBridge.nativePairExternal(sock)
                            }
                        }, enabled = !s.busy) { Text("Root usbmuxd + Pair") }
                        Button(onClick = { run("install") { NativeBridge.nativeInstall(s.ipaPath) } }, enabled = !s.busy && s.ipaPath.isNotEmpty()) { Text("Install IPA") }
                    }
                }
            }

            if (s.busy) {
                Row(verticalAlignment = Alignment.CenterVertically) {
                    CircularProgressIndicator(Modifier.height(24.dp))
                    Text(" working…", modifier = Modifier.padding(start = 8.dp))
                }
            }

            Card(Modifier.fillMaxWidth()) {
                Column(Modifier.padding(16.dp)) {
                    Text("Log", style = MaterialTheme.typography.titleMedium)
                    Text(s.log.joinToString("\n"), style = MaterialTheme.typography.bodySmall)
                }
            }
        }
    }

    if (s.needs2fa) {
        AlertDialog(
            onDismissRequest = { s.needs2fa = false },
            title = { Text("Two-factor authentication") },
            text = {
                Column {
                    Text("Enter the 6-digit code from your trusted device, or request SMS.")
                    OutlinedTextField(
                        s.code, { s.code = it },
                        label = { Text("Code") },
                        keyboardOptions = KeyboardOptions(keyboardType = KeyboardType.Number),
                        singleLine = true
                    )
                }
            },
            confirmButton = {
                TextButton(onClick = {
                    s.needs2fa = false
                    run("2fa") { NativeBridge.nativeTwoFactor(s.code) }
                }) { Text("Verify") }
            },
            dismissButton = {
                TextButton(onClick = { s.needs2fa = false }) { Text("Cancel") }
            }
        )
    }
}
