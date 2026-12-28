package app.cloudchromium.mobile

import android.annotation.SuppressLint
import android.os.Bundle
import android.content.Intent
import android.webkit.*
import androidx.activity.ComponentActivity
import androidx.activity.compose.*
import androidx.compose.foundation.*
import androidx.compose.foundation.layout.*
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.foundation.text.*
import androidx.compose.material.icons.Icons
import androidx.compose.material.icons.filled.*
import androidx.compose.material3.*
import androidx.compose.runtime.*
import androidx.compose.ui.Modifier
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.platform.LocalFocusManager
import androidx.compose.ui.text.input.*
import androidx.compose.ui.unit.dp
import androidx.compose.ui.viewinterop.AndroidView
import androidx.webkit.WebViewCompat
import androidx.webkit.WebViewFeature
import org.json.*
import java.util.UUID

private val Purple = Color(0xff6643c7)
private val sections = listOf("Browser", "Spaces", "Agents", "Machines", "Vault")
private val symbols = listOf(Icons.Default.Home, Icons.Default.List, Icons.Default.Person, Icons.Default.Settings, Icons.Default.Lock)

class MainActivity : ComponentActivity() {
    private val cache = mutableMapOf<String, WebView>()
    private val spaces = mutableStateListOf<Space>()
    private var active by mutableIntStateOf(0)
    private var section by mutableIntStateOf(0)
    private var tabs by mutableStateOf(false)
    private var incoming by mutableStateOf<String?>(null)
    private val multiple by lazy { WebViewFeature.isFeatureSupported(WebViewFeature.MULTI_PROFILE) }
    private val prefs by lazy { getSharedPreferences("library", MODE_PRIVATE) }

    override fun onCreate(state: Bundle?) {
        super.onCreate(state)
        val data = runCatching {
            val rows = JSONArray(prefs.getString("spaces", "[]"))
            List(rows.length()) { i ->
                val row = rows.getJSONObject(i)
                val entries = row.getJSONArray("tabs")
                val restored = List(entries.length()) { Tab(url = entries.getString(it)) }
                Space(row.getString("name"), row.getString("profile"), restored,
                    row.getInt("selected").coerceIn(restored.indices.first, restored.indices.last))
            }
        }.getOrNull()
        spaces.addAll(data.orEmpty().ifEmpty { listOf(Space("Personal", "Default")) })
        active = prefs.getInt("active", 0).coerceIn(spaces.indices.first, spaces.indices.last)
        if (state == null && intent.action == Intent.ACTION_SEND) {
            incoming = intent.getStringExtra(Intent.EXTRA_TEXT)?.let(::target)
        }
        setContent {
            MaterialTheme(colorScheme = lightColorScheme(primary = Purple, background = Color(0xfff6f5fb),
                surface = Color.White, onSurface = Color(0xff221c35))) {
                val space = spaces[active]
                Scaffold(bottomBar = {
                    NavigationBar(containerColor = Color.White) {
                        sections.forEachIndexed { index, name ->
                            NavigationBarItem(selected = section == index, onClick = {
                                tabs = false
                                section = index
                            }, icon = { Icon(symbols[index], null) }, label = { Text(name, maxLines = 1) })
                        }
                    }
                }) { padding ->
                    Column(Modifier.fillMaxSize().padding(padding)) {
                        when {
                            section == 1 -> Spaces(space)
                            section > 1 -> Connected(section, space.current.url)
                            tabs -> Tabs(space)
                            else -> key(space.current.id) { Browser(space) }
                        }
                    }
                }
                BackHandler(section != 0 || tabs) { section = 0; tabs = false }
                incoming?.let { url ->
                    AlertDialog(onDismissRequest = { incoming = null }, title = { Text("Open in ${space.name}?") },
                        text = { Text(url) }, confirmButton = { TextButton(onClick = {
                            change(space.open(url)); incoming = null
                        }) { Text("Open") } }, dismissButton = { TextButton(onClick = { incoming = null }) { Text("Cancel") } })
                }
            }
        }
    }

    private fun change(space: Space) { spaces[active] = space; save() }

    private fun save() {
        val rows = JSONArray()
        spaces.forEach { s ->
            rows.put(JSONObject().put("name", s.name).put("profile", s.profile)
                .put("tabs", JSONArray(s.tabs.map { it.url })).put("selected", s.selected))
        }
        prefs.edit().putInt("active", active).putString("spaces", rows.toString()).apply()
    }

    @SuppressLint("SetJavaScriptEnabled")
    private fun web(space: Space): WebView = cache.getOrPut(space.current.id) {
        val id = space.current.id
        WebView(this).apply {
            if (space.profile != "Default") WebViewCompat.setProfile(this, space.profile)
            settings.javaScriptEnabled = true
            settings.domStorageEnabled = true
            settings.allowFileAccess = false
            settings.allowContentAccess = false
            settings.mixedContentMode = WebSettings.MIXED_CONTENT_NEVER_ALLOW
            webViewClient = object : WebViewClient() {
                override fun shouldOverrideUrlLoading(view: WebView, request: WebResourceRequest) =
                    request.url.scheme !in listOf("https", "http")
                override fun doUpdateVisitedHistory(view: WebView, url: String, reload: Boolean) {
                    if (target(url) == null) return
                    val index = spaces.indexOfFirst { s -> s.tabs.any { it.id == id } }
                    if (index < 0) return
                    val old = spaces[index]
                    spaces[index] = old.copy(tabs = old.tabs.map { if (it.id == id) it.copy(url = url) else it })
                    save()
                }
            }
            if (space.current.url.isNotEmpty()) loadUrl(space.current.url)
        }
    }

    @Composable private fun ColumnScope.Browser(space: Space) {
        if (!multiple && space.profile != "Default") {
            Heading("Profile unavailable")
            Text("Update Android System WebView to open this isolated Space.", Modifier.padding(20.dp))
            return
        }
        val tab = space.current
        var query by remember(tab.url) { mutableStateOf(tab.url) }
        var invalid by remember { mutableStateOf(false) }
        val focus = LocalFocusManager.current
        val view = remember { web(space) }
        fun go() {
            val url = target(query)
            invalid = url == null
            if (url != null) {
                focus.clearFocus()
                change(space.copy(tabs = space.tabs.map { if (it.id == tab.id) it.copy(url = url) else it }))
                view.loadUrl(url)
            }
        }
        if (tab.url.isBlank()) Heading(space.name)
        Row(Modifier.fillMaxWidth().padding(10.dp)) {
            OutlinedTextField(query, { query = it; invalid = false }, Modifier.weight(1f),
                singleLine = true, placeholder = { Text("Search or enter address") },
                isError = invalid, shape = RoundedCornerShape(18.dp),
                keyboardOptions = KeyboardOptions(keyboardType = KeyboardType.Uri, imeAction = ImeAction.Go),
                keyboardActions = KeyboardActions(onGo = { go() }),
                trailingIcon = { IconButton(onClick = { go() }) { Icon(Icons.Default.ArrowForward, "Go") } })
            TextButton(onClick = { tabs = true }) { Text("Tabs ${space.tabs.size}") }
        }
        if (invalid) Text("Enter a web address or search.", Modifier.padding(horizontal = 16.dp))
        if (tab.url.isEmpty()) {
            Heading("Continue")
            Column(Modifier.verticalScroll(rememberScrollState())) {
                space.tabs.forEachIndexed { i, t ->
                    if (t.url.isNotBlank()) Entry(t.url) { change(space.copy(selected = i)) }
                }
                Entry("Manage Spaces") { section = 1 }
            }
        } else {
            AndroidView(factory = { view }, modifier = Modifier.fillMaxWidth().weight(1f))
            Row(Modifier.fillMaxWidth(), horizontalArrangement = Arrangement.SpaceEvenly) {
                IconButton(onClick = { view.goBack() }) { Icon(Icons.Default.ArrowBack, "Back") }
                IconButton(onClick = { view.goForward() }) { Icon(Icons.Default.ArrowForward, "Forward") }
                IconButton(onClick = { view.reload() }) { Icon(Icons.Default.Refresh, "Reload") }
                IconButton(onClick = { change(space.open()) }) { Icon(Icons.Default.Add, "New tab") }
                IconButton(onClick = { section = 3 }) { Icon(Icons.Default.Send, "Send link") }
            }
        }
    }

    @Composable private fun Tabs(space: Space) {
        Heading("Tabs · ${space.name}")
        Entry("+  New tab") { change(space.open()); tabs = false }
        Column(Modifier.verticalScroll(rememberScrollState())) {
            space.tabs.forEachIndexed { i, tab ->
                Row {
                    Box(Modifier.weight(1f)) {
                        Entry(tab.url.ifBlank { "New tab" }) { change(space.copy(selected = i)); tabs = false }
                    }
                    IconButton(onClick = {
                        cache.remove(tab.id)?.destroy()
                        change(space.close(i))
                    }) { Icon(Icons.Default.Close, "Close tab") }
                }
            }
        }
    }

    @Composable private fun Spaces(current: Space) {
        var name by remember { mutableStateOf("") }
        var isolate by remember { mutableStateOf(false) }
        Column(Modifier.verticalScroll(rememberScrollState())) {
            Heading("Spaces")
            spaces.forEachIndexed { i, s ->
                val owner = spaces.first { it.profile == s.profile }.name
                Entry("${s.name} · ${s.tabs.size} tabs\nProfile · $owner") { active = i; save(); section = 0 }
            }
            OutlinedTextField(name, { name = it.take(50) }, Modifier.padding(16.dp),
                singleLine = true, label = { Text("New Space name") })
            Row {
                Checkbox(isolate, { isolate = it }, enabled = multiple)
                Text(if (multiple) "Use a separate profile" else "Update WebView for profile isolation", Modifier.padding(12.dp))
            }
            Button(onClick = {
                spaces.add(Space(name.trim(), if (isolate) UUID.randomUUID().toString() else current.profile))
                active = spaces.lastIndex; save(); section = 0
            }, enabled = name.isNotBlank() && spaces.none { it.name.equals(name.trim(), true) },
                modifier = Modifier.padding(16.dp)) { Text("Create Space") }
        }
    }

    override fun onDestroy() {
        cache.values.forEach { it.destroy() }
        super.onDestroy()
    }
}

@Composable fun Heading(text: String) {
    Text(text, style = MaterialTheme.typography.headlineMedium, modifier = Modifier.padding(18.dp))
}

@Composable fun Entry(text: String, onClick: () -> Unit) {
    Surface(Modifier.fillMaxWidth().padding(horizontal = 14.dp, vertical = 4.dp).clickable(onClick = onClick),
        shape = RoundedCornerShape(16.dp)) { Text(text, Modifier.padding(16.dp), maxLines = 3) }
}

@Composable fun Connected(index: Int, url: String) {
    Heading(sections[index])
    Text("Connect a Linux computer to continue.", Modifier.padding(18.dp))
    if (index == 3 && url.isNotEmpty()) Text(url, Modifier.padding(18.dp))
}
