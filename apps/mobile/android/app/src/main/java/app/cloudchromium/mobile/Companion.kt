package app.cloudchromium.mobile

import android.app.Activity
import android.hardware.biometrics.BiometricManager
import android.hardware.biometrics.BiometricPrompt
import android.os.Build
import android.os.CancellationSignal
import android.security.keystore.KeyGenParameterSpec
import android.security.keystore.KeyProperties
import android.util.Base64
import androidx.compose.foundation.layout.*
import androidx.compose.foundation.rememberScrollState
import androidx.compose.foundation.verticalScroll
import androidx.compose.material3.*
import androidx.compose.runtime.*
import androidx.compose.ui.Modifier
import androidx.compose.ui.platform.LocalContext
import androidx.compose.ui.text.input.PasswordVisualTransformation
import androidx.compose.ui.unit.dp
import kotlinx.coroutines.*
import org.json.JSONObject
import java.net.URL
import java.security.*
import java.security.interfaces.ECPublicKey
import java.security.spec.ECGenParameterSpec
import javax.net.ssl.HttpsURLConnection

private const val alias = "mobile-approval-v1"
private fun encode(bytes: ByteArray) = Base64.encodeToString(bytes, Base64.NO_WRAP)

private fun provision(activity: Activity): String? {
    if (Build.VERSION.SDK_INT < 30 || activity.getSystemService(BiometricManager::class.java)
            .canAuthenticate(BiometricManager.Authenticators.BIOMETRIC_STRONG) != BiometricManager.BIOMETRIC_SUCCESS) return null
    val generator = KeyPairGenerator.getInstance("EC", "AndroidKeyStore")
    generator.initialize(KeyGenParameterSpec.Builder(alias, KeyProperties.PURPOSE_SIGN)
        .setAlgorithmParameterSpec(ECGenParameterSpec("secp256r1"))
        .setDigests(KeyProperties.DIGEST_SHA256).setUserAuthenticationRequired(true)
        .setUserAuthenticationParameters(0, KeyProperties.AUTH_BIOMETRIC_STRONG)
        .setInvalidatedByBiometricEnrollment(true).build())
    val point = (generator.generateKeyPair().public as ECPublicKey).w
    fun coordinate(n: java.math.BigInteger) = (ByteArray(32) + n.toByteArray()).takeLast(32).toByteArray()
    return encode(byteArrayOf(4) + coordinate(point.affineX) + coordinate(point.affineY))
}

private fun approve(activity: Activity, challenge: String, result: (String?) -> Unit) {
    val key = KeyStore.getInstance("AndroidKeyStore").apply { load(null) }.getKey(alias, null) as PrivateKey
    val signature = Signature.getInstance("SHA256withECDSA").apply { initSign(key) }
    val prompt = BiometricPrompt.Builder(activity).setTitle("Approve one saved login")
        .setNegativeButton("Cancel", activity.mainExecutor) { _, _ -> result(null) }.build()
    prompt.authenticate(BiometricPrompt.CryptoObject(signature), CancellationSignal(), activity.mainExecutor,
        object : BiometricPrompt.AuthenticationCallback() {
            override fun onAuthenticationError(code: Int, message: CharSequence) = result(null)
            override fun onAuthenticationSucceeded(auth: BiometricPrompt.AuthenticationResult) {
                result(runCatching {
                    val signer = auth.cryptoObject!!.signature!!
                    signer.update(challenge.toByteArray())
                    encode(signer.sign())
                }.getOrNull())
            }
        })
}

private fun post(host: String, token: String, body: JSONObject): JSONObject {
    val connection = URL("https://$host:7844/mobile/v1").openConnection() as HttpsURLConnection
    try {
        connection.instanceFollowRedirects = false
        connection.connectTimeout = 8000
        connection.readTimeout = 12000
        connection.useCaches = false
        connection.requestMethod = "POST"
        connection.setRequestProperty("Authorization", "Bearer $token")
        connection.setRequestProperty("Content-Type", "application/json")
        connection.doOutput = true
        connection.outputStream.use { it.write(body.toString().toByteArray()) }
        check(connection.responseCode == 200)
        return JSONObject(connection.inputStream.bufferedReader().use { it.readText() })
    } finally { connection.disconnect() }
}

@Composable fun Connected(index: Int, url: String) {
    val activity = LocalContext.current as Activity
    val prefs = remember { activity.getSharedPreferences("phone", Activity.MODE_PRIVATE) }
    var host by remember { mutableStateOf(prefs.getString("host", "")!!) }
    var invite by remember { mutableStateOf("") }
    var state by remember { mutableStateOf<JSONObject?>(null) }
    var note by remember { mutableStateOf("") }
    var busy by remember { mutableStateOf(false) }
    val scope = rememberCoroutineScope()
    fun clear() {
        prefs.edit().clear().apply()
        state = null
        host = ""
        runCatching { KeyStore.getInstance("AndroidKeyStore").apply { load(null) }.deleteEntry(alias) }
    }
    fun request(op: String, id: String = "", proof: String? = null) {
        if (busy) return
        busy = true
        note = ""
        scope.launch {
            try {
                val body = JSONObject().put("op", op).put("id", id).put("proof", proof)
                if (op == "pair") {
                    val match = invitation(invite) ?: error("Invalid invitation")
                    val key = withContext(Dispatchers.IO) { runCatching { provision(activity) }.getOrNull() }
                    body.put("key", key)
                    val response = withContext(Dispatchers.IO) { post(match.first, match.second, body) }
                    prefs.edit().putString("host", match.first).putString("token", response.getString("token")).apply()
                    host = match.first
                    invite = ""
                    note = if (key == null) "Paired without biometric approvals." else "Paired."
                } else {
                    if (op == "send") body.put("url", url)
                    val token = prefs.getString("token", null) ?: error("No pairing")
                    val response = withContext(Dispatchers.IO) { post(host, token, body) }
                    state = if (op == "status") response else null
                    note = when (op) {
                        "allow" -> "Decision sent. Check the computer for any further unlock."
                        "deny" -> "Declined."
                        "stop" -> "Agent stopped."
                        "send" -> "Link sent."
                        "forget" -> { clear(); "Disconnected." }
                        else -> ""
                    }
                }
            } catch (e: Exception) {
                state = null
                note = "Request unavailable. Check Tailscale, the invitation or the pending task."
            } finally { busy = false }
        }
    }
    LaunchedEffect(index, host) {
        state = null
        if (host.isNotEmpty() && index != 3) request("status")
    }
    Column(Modifier.fillMaxWidth().verticalScroll(rememberScrollState()).padding(16.dp),
        verticalArrangement = Arrangement.spacedBy(10.dp)) {
        Heading(listOf("Agents", "Machines", "Vault")[index - 2])
        if (host.isEmpty()) {
            Text("Connect a Linux computer over Tailscale from Machines.")
            if (index == 3) {
                OutlinedTextField(invite, { invite = it.trim() }, singleLine = true,
                    visualTransformation = PasswordVisualTransformation(), label = { Text("Private invitation") })
                invitation(invite)?.let { Text(it.first) }
                Button({ request("pair") }, enabled = !busy && invitation(invite) != null) { Text("Pair computer") }
            }
        } else {
            Text(host, style = MaterialTheme.typography.titleMedium)
            if (index == 3) {
                if (url.isNotBlank()) {
                    Text(url)
                    Button({ request("send") }, enabled = !busy) { Text("Send this link") }
                }
                OutlinedButton({ request("forget") }, enabled = !busy) { Text("Disconnect") }
                TextButton({ clear(); note = "Stop the desktop companion to revoke access." }, enabled = !busy) {
                    Text("Forget locally")
                }
            } else {
                Button({ request("status") }, enabled = !busy) { Text("Refresh") }
                val rows = state?.optJSONArray(if (index == 2) "agents" else "asks")
                if (rows?.length() == 0) Text(if (index == 2) "No active agents." else "No pending saved logins.")
                repeat(rows?.length() ?: 0) { i ->
                    val row = rows!!.getJSONObject(i)
                    val id = row.getString("id")
                    Card(Modifier.fillMaxWidth(), shape = androidx.compose.foundation.shape.RoundedCornerShape(22.dp)) {
                        Column(Modifier.padding(16.dp)) {
                            Text(row.optString(if (index == 2) "client" else "site"), style = MaterialTheme.typography.titleLarge)
                            if (index == 4) Text("Profile · " + row.optString("profile"))
                            Text("Task · " + row.optString("task"))
                            if (index == 2) {
                                OutlinedButton({ request("stop", id) }, enabled = !busy) { Text("Stop agent") }
                            } else {
                                val challenge = row.optString("challenge")
                                Button({
                                    busy = true
                                    runCatching {
                                        approve(activity, challenge) { proof ->
                                            busy = false
                                            if (proof != null) request("allow", id, proof) else note = "Approval cancelled."
                                        }
                                    }.onFailure { busy = false; note = "Biometric key unavailable." }
                                }, enabled = !busy && challenge.isNotBlank()) { Text("Allow once") }
                                TextButton({ request("deny", id) }, enabled = !busy) { Text("Decline") }
                            }
                        }
                    }
                }
            }
        }
        if (busy) LinearProgressIndicator()
        Text(note)
    }
}
