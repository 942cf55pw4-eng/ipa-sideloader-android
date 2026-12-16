package com.opencode.sideload

import org.json.JSONObject
import java.net.HttpURLConnection
import java.net.URL

/**
 * Fetches anisette headers from SideStore's public v3 server.
 *
 * The server answers a plain GET with a JSON object of `X-Apple-I-*` headers:
 *   {"X-Apple-I-MD":"...","X-Apple-I-MD-M":"...","X-MMe-Client-Info":"...", ...}
 * The JSON is passed verbatim to the native auth bridge, which builds the
 * GrandSlam SRP request from it. No proprietary Apple library and no WASM.
 */
object AnisetteProvider {
    private const val ENDPOINT = "https://ani.sidestore.io"
    private const val MAX_AGE_MS = 50_000L

    @Volatile
    private var cached: Pair<String, Long>? = null

    fun headers(forceRefresh: Boolean = false): String {
        val now = System.currentTimeMillis()
        if (!forceRefresh) {
            cached?.let { (json, at) ->
                if (now - at < MAX_AGE_MS) return json
            }
        }

        val conn = URL(ENDPOINT).openConnection() as HttpURLConnection
        conn.requestMethod = "GET"
        conn.connectTimeout = 15_000
        conn.readTimeout = 15_000
        val code: Int
        val body: String
        try {
            code = conn.responseCode
            body = conn.inputStream.bufferedReader().use { it.readText() }
        } finally {
            conn.disconnect()
        }
        if (code != HttpURLConnection.HTTP_OK) {
            throw IllegalStateException("anisette HTTP $code: $body")
        }
        JSONObject(body) // fail early on malformed response

        cached = body to System.currentTimeMillis()
        return body
    }
}
