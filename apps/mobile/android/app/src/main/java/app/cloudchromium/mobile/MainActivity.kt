package app.cloudchromium.mobile

import android.annotation.SuppressLint
import android.os.Bundle
import android.content.Intent
import android.webkit.*
import androidx.activity.ComponentActivity
import androidx.activity.enableEdgeToEdge
import androidx.activity.SystemBarStyle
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
import androidx.compose.ui.Alignment
import androidx.compose.ui.text.font.FontFamily
import androidx.compose.ui.unit.sp
import androidx.compose.ui.graphics.Color
import androidx.compose.ui.platform.LocalFocusManager
import androidx.compose.ui.text.input.*
import androidx.compose.ui.unit.dp
import androidx.compose.ui.viewinterop.AndroidView
import androidx.webkit.WebViewCompat
import androidx.webkit.WebViewFeature
import org.json.*
import java.util.UUID

@OptIn(ExperimentalMaterial3Api::class)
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
        enableEdgeToEdge(statusBarStyle = SystemBarStyle.light(0, 0), navigationBarStyle = SystemBarStyle.light(0, 0))
        val data = runCatching {
            val rows = JSONArray(prefs.getString("spaces", "[]"))
            List(rows.length()) { i ->
                val row = rows.getJSONObject(i)
                val entries = row.getJSONArray("tabs")
                val restored = List(entries.length()) { Tab(url = entries.getString(it)) }
                Space(row.getString("name"), row.getString("profile"), restored,
                    row.getInt("selected").coerceIn(restored.indices.first, restored.indices.last),
                    row.optJSONArray("favorites")?.let { links ->
                        List(links.length()) { links.getString(it) }
                    } ?: startLinks)
            }
        }.getOrNull()
        spaces.addAll(data.orEmpty().ifEmpty { listOf(Space("Personal", "Default")) })
        active = prefs.getInt("active", 0).coerceIn(spaces.indices.first, spaces.indices.last)
        if (state == null && intent.action == Intent.ACTION_SEND) {
            incoming = intent.getStringExtra(Intent.EXTRA_TEXT)?.let(::target)
        }
        setContent {
            MaterialTheme(colorScheme = lightColorScheme(primary = Ink, background = Cream,
                surface = Cream, onSurface = Ink, onBackground = Ink, surfaceVariant = Color.White,
                surfaceContainerHighest = Color.White, secondaryContainer = Color(0xfff5dfd4))) {
                val space = spaces[active]
                Box(Modifier.fillMaxSize()) {
                    DawnSky()
                    Column(Modifier.fillMaxSize().safeDrawingPadding().imePadding(), horizontalAlignment = Alignment.CenterHorizontally) {
                        Column(Modifier.weight(1f)) {
                            key(space.current.id) { Browser(space) }
                        }
                        Dock(space.tabs.size) { i ->
                            when (i) {
                                0 -> section = 1
                                1 -> section = 2
                                2 -> change(space.open())
                                3 -> section = 3
                                4 -> tabs = true
                            }
                        }
                    }
                }
                if (section != 0 || tabs) {
                    ModalBottomSheet(onDismissRequest = { section = 0; tabs = false },
                        sheetState = rememberModalBottomSheetState(skipPartiallyExpanded = true),
                        containerColor = Cream, shape = RoundedCornerShape(topStart = 30.dp, topEnd = 30.dp)) {
                        when {
                            section == 1 -> Spaces(space)
                            section > 1 -> Connected(section, space.current.url)
                            tabs -> Tabs(space)
                        }
                    }
                }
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
                .put("favorites", JSONArray(s.favorites))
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
        fun go(input: String = query) {
            val url = target(input)
            invalid = url == null
            if (url != null) {
                focus.clearFocus()
                change(space.copy(tabs = space.tabs.map { if (it.id == tab.id) it.copy(url = url) else it }))
                view.loadUrl(url)
            }
        }
        if (tab.url.isBlank()) {
            if (invalid) Text("Enter a web address or search.", Modifier.padding(horizontal = 16.dp))
            Daybreak(space, query, { query = it; invalid = false }, { go(it) }, { section = it },
                { change(space.copy(selected = it)) }, { change(space.copy(favorites = it)) })
            return
        }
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
        AndroidView(factory = { view }, modifier = Modifier.fillMaxWidth().weight(1f))
        Row(Modifier.fillMaxWidth(), horizontalArrangement = Arrangement.SpaceEvenly) {
            IconButton(onClick = { view.goBack() }) { Icon(Icons.Default.ArrowBack, "Back") }
            IconButton(onClick = { view.goForward() }) { Icon(Icons.Default.ArrowForward, "Forward") }
            IconButton(onClick = { view.reload() }) { Icon(Icons.Default.Refresh, "Reload") }
            val saved = tab.url in space.favorites
            IconButton(onClick = {
                change(space.copy(favorites = if (saved) space.favorites - tab.url else space.favorites + tab.url))
            }) { Icon(Icons.Default.Star, if (saved) "Remove favorite" else "Add favorite",
                tint = if (saved) Color(0xffb14124) else Ink.copy(alpha = .5f)) }
            IconButton(onClick = { section = 3 }) { Icon(Icons.Default.Send, "Send link") }
        }
    }

    @Composable private fun Tabs(space: Space) {
        var filter by remember { mutableStateOf("") }
        Heading("Tabs · ${space.name}")
        OutlinedTextField(filter, { filter = it }, Modifier.padding(horizontal = 16.dp), singleLine = true, label = { Text("Find a tab") })
        Entry("+  New tab") { change(space.open()); tabs = false }
        Column(Modifier.verticalScroll(rememberScrollState())) {
            space.tabs.forEachIndexed { i, tab ->
                if (!tab.url.ifBlank { "New tab" }.contains(filter, true)) return@forEachIndexed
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
                val count = if (s.tabs.size == 1) "1 tab" else "${s.tabs.size} tabs"
                Entry("${s.name} · $count\nProfile · $owner") { active = i; save(); section = 0 }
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
    Text(text, fontFamily = FontFamily.Serif, fontSize = 30.sp, lineHeight = 34.sp, modifier = Modifier.padding(18.dp))
}

@Composable fun Entry(text: String, onClick: () -> Unit) {
    Surface(Modifier.fillMaxWidth().padding(horizontal = 14.dp, vertical = 4.dp).clickable(onClick = onClick),
        color = Color.White, shape = RoundedCornerShape(16.dp)) { Text(text, Modifier.padding(16.dp), maxLines = 3) }
}
