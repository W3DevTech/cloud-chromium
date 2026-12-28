package app.cloudchromium.mobile

import androidx.compose.foundation.*
import androidx.compose.foundation.layout.*
import androidx.compose.foundation.shape.CircleShape
import androidx.compose.foundation.shape.RoundedCornerShape
import androidx.compose.foundation.text.*
import androidx.compose.material3.*
import androidx.compose.runtime.*
import androidx.compose.ui.Alignment
import androidx.compose.ui.Modifier
import androidx.compose.ui.geometry.Offset
import androidx.compose.ui.graphics.*
import androidx.compose.ui.graphics.drawscope.Stroke
import androidx.compose.ui.graphics.drawscope.scale
import androidx.compose.ui.graphics.vector.PathParser
import androidx.compose.ui.layout.ContentScale
import androidx.compose.ui.platform.LocalConfiguration
import androidx.compose.ui.res.painterResource
import androidx.compose.ui.semantics.*
import androidx.compose.ui.text.font.*
import androidx.compose.ui.text.input.*
import androidx.compose.ui.text.style.*
import androidx.compose.ui.unit.*
import java.time.LocalTime
import kotlinx.coroutines.delay

val Ink = Color(0xff242324)
val Cream = Color(0xfffffaf5)
private val Paper = Color.White.copy(alpha = .87f)
private val Muted = Color(0xff665f60)
private val outline = BorderStroke(1.dp, Ink.copy(alpha = .08f))

private val strokes = mapOf(
    "stack" to "M3 8l9-5 9 5-9 5zM3 12l9 5 9-5M3 16l9 5 9-5",
    "star" to "M12 2Q12 12 2 12Q12 12 12 22Q12 12 22 12Q12 12 12 2Z",
    "machine" to "M3 4h18v13H3zM8 21h8M12 17v4",
    "tabs" to "M8 3h8q5 0 5 5v8q0 5-5 5H8q-5 0-5-5V8q0-5 5-5",
    "lock" to "M5 10h14v11H5zM8 10V7a4 4 0 0 1 8 0v3M12 14v3",
    "down" to "M6 9l6 6 6-6", "go" to "M6 18L18 6M7 6h11v11",
    "plus" to "M5 12h14M12 5v14", "right" to "M9 5l7 7-7 7",
    "search" to "M17 10a7 7 0 1 1-14 0 7 7 0 1 1 14 0M15 15l6 6"
)

@Composable private fun Glyph(name: String, edge: Int = 23, color: Color = Ink) {
    val path = remember(name) { PathParser().parsePathString(strokes.getValue(name)).toPath() }
    Canvas(Modifier.size(edge.dp)) {
        scale(size.width / 24f, pivot = Offset.Zero) {
            drawPath(path, color, style = Stroke(1.8f, cap = StrokeCap.Round, join = StrokeJoin.Round))
        }
    }
}

@Composable fun DawnSky() {
    BoxWithConstraints(Modifier.fillMaxSize().background(Cream)) {
        val height = maxHeight.coerceIn(580.dp, 940.dp)
        Canvas(Modifier.fillMaxWidth().height(height)) {
            drawRect(Brush.verticalGradient(0f to Color(0xffc2d4f7), .38f to Color(0xfffff1db), .65f to Cream))
            scale(1f, .52f, pivot = Offset(size.width * .9f, size.height * .12f)) {
                drawRect(Brush.radialGradient(listOf(Color(0xfff8cec9), Color.Transparent),
                    Offset(size.width * .9f, size.height * .12f), size.width * .78f),
                    topLeft = Offset(0f, -size.height), size = size.copy(height = size.height * 3))
            }
        }
    }
}

@Composable fun Dock(count: Int, choose: (Int) -> Unit) {
    Surface(Modifier.padding(16.dp, 10.dp).widthIn(max = 520.dp).fillMaxWidth(),
        shape = CircleShape, color = Paper, border = outline, shadowElevation = 4.dp) {
        Row(Modifier.padding(horizontal = 8.dp, vertical = 4.dp), horizontalArrangement = Arrangement.SpaceBetween) {
            listOf("Spaces", "Agents", "New tab", "Machines", "Tabs").forEachIndexed { i, label ->
                IconButton({ choose(i) }, Modifier.semantics { contentDescription = label }) {
                    if (i == 2) Box(Modifier.size(42.dp).background(Ink, CircleShape), contentAlignment = Alignment.Center) {
                        Glyph("plus", color = Color.White)
                    } else Box(contentAlignment = Alignment.Center) {
                        Glyph(listOf("stack", "star", "", "machine", "tabs")[i], 25)
                        if (i == 4) Text(if (count > 99) "+" else count.toString(), fontSize = 10.sp, fontWeight = FontWeight.Bold)
                    }
                }
            }
        }
    }
}

@OptIn(ExperimentalFoundationApi::class)
@Composable fun Daybreak(space: Space, query: String, edit: (String) -> Unit, go: (String) -> Unit,
                        choose: (Int) -> Unit, select: (Int) -> Unit, favorites: (List<String>) -> Unit) {
    val compact = LocalConfiguration.current.screenHeightDp <= 700
    var hour by remember { mutableIntStateOf(LocalTime.now().hour) }
    LaunchedEffect(Unit) { while (true) { delay(60000); hour = LocalTime.now().hour } }
    var removing by remember { mutableStateOf<String?>(null) }
    Column(Modifier.fillMaxSize().verticalScroll(rememberScrollState()), horizontalAlignment = Alignment.CenterHorizontally) {
        Row(Modifier.padding(16.dp, 6.dp).widthIn(max = 620.dp).fillMaxWidth(),
            horizontalArrangement = Arrangement.SpaceBetween) {
            Surface({ choose(1) }, Modifier.weight(1f, fill = false), shape = CircleShape, color = Paper, border = outline) {
                Row(Modifier.heightIn(min = 48.dp).padding(horizontal = 15.dp),
                    verticalAlignment = Alignment.CenterVertically, horizontalArrangement = Arrangement.spacedBy(8.dp)) {
                    Glyph("stack", 18)
                    Text(space.name, Modifier.weight(1f, fill = false), maxLines = 1, overflow = TextOverflow.Ellipsis, fontWeight = FontWeight.Medium)
                    Glyph("down", 15)
                }
            }
            IconButton({ choose(4) }, Modifier.background(Paper, CircleShape).semantics { contentDescription = "Vault" }) { Glyph("lock", 20) }
        }
        Text(greeting(hour), Modifier.padding(top = if (compact) 10.dp else 22.dp, start = 12.dp, end = 12.dp),
            fontFamily = FontFamily.Serif, fontSize = 37.sp, lineHeight = 42.sp, letterSpacing = (-1.6).sp, textAlign = TextAlign.Center)
        BoxWithConstraints(Modifier.fillMaxWidth(), contentAlignment = Alignment.BottomCenter) {
            val artHeight = if (compact) 188.dp else (maxWidth * .66f).coerceIn(210.dp, 315.dp)
            Image(painterResource(R.drawable.daybreak), null, Modifier.fillMaxWidth().height(artHeight).padding(bottom = 25.dp),
                contentScale = ContentScale.FillBounds)
            Surface(Modifier.padding(horizontal = 18.dp).widthIn(max = 580.dp).fillMaxWidth(),
                shape = CircleShape, color = Color(0xfffffcfa), border = outline, shadowElevation = 3.dp) {
                Row(Modifier.heightIn(min = 54.dp).padding(start = 16.dp), verticalAlignment = Alignment.CenterVertically) {
                    Glyph("search", 21)
                    BasicTextField(query, edit, Modifier.weight(1f).padding(horizontal = 10.dp, vertical = 14.dp)
                        .semantics { contentDescription = "Search or type a URL" }, singleLine = true,
                        textStyle = MaterialTheme.typography.bodyMedium.copy(color = Ink),
                        keyboardOptions = KeyboardOptions(keyboardType = KeyboardType.Uri, imeAction = ImeAction.Go),
                        keyboardActions = KeyboardActions(onGo = { go(query) }),
                        decorationBox = { field -> Box { if (query.isEmpty()) Text("Search or type a URL", color = Muted); field() } })
                    IconButton({ go(query) }, Modifier.semantics { contentDescription = "Go" }) { Glyph("go", 19) }
                }
            }
        }
        Column(Modifier.widthIn(max = 620.dp).padding(horizontal = 20.dp)) {
            space.favorites.chunked(4).forEach { group ->
                Row(Modifier.fillMaxWidth().padding(top = if (compact) 13.dp else 18.dp), horizontalArrangement = Arrangement.SpaceBetween) {
                    group.forEach { link ->
                        val i = space.favorites.indexOf(link) % 4
                        val label = linkName(link)
                        Column(Modifier.widthIn(min = 52.dp, max = 68.dp).combinedClickable(onClick = { go(link) },
                            onLongClickLabel = "Remove favorite", onLongClick = { removing = link }),
                            horizontalAlignment = Alignment.CenterHorizontally) {
                            Surface(Modifier.size(42.dp), RoundedCornerShape(14.dp),
                                color = listOf(Color.White, Color.White, Ink, Color(0xffe64e62))[i], shadowElevation = 1.dp) {
                                Box(contentAlignment = Alignment.Center) {
                                    Text(if (link == startLinks.first()) "◆" else label.take(1).uppercase(),
                                        fontFamily = FontFamily.Serif, fontWeight = FontWeight.Bold, fontSize = 20.sp,
                                        color = if (i == 0) Color(0xff337960) else if (i == 1) Ink else Color.White)
                                }
                            }
                            Text(label, Modifier.padding(top = 6.dp), fontSize = 12.sp, maxLines = 1, overflow = TextOverflow.Ellipsis)
                        }
                    }
                }
            }
            Text("Continue browsing", Modifier.padding(top = if (compact) 15.dp else 22.dp, bottom = 8.dp), color = Muted, fontWeight = FontWeight.SemiBold)
            val pages = space.tabs.indices.reversed().filter { space.tabs[it].url.isNotBlank() }
            if (pages.isEmpty()) Text("Open tabs in this Space will appear here.", color = Muted, fontSize = 13.sp)
            pages.forEach { i ->
                val url = space.tabs[i].url
                Row(Modifier.fillMaxWidth().clickable { select(i) }.padding(vertical = 13.dp),
                    verticalAlignment = Alignment.CenterVertically, horizontalArrangement = Arrangement.spacedBy(12.dp)) {
                    Glyph("go", 20)
                    Column(Modifier.weight(1f)) {
                        Text(linkName(url), fontWeight = FontWeight.SemiBold, maxLines = 1, overflow = TextOverflow.Ellipsis)
                        Text(url, color = Muted, fontSize = 12.sp, maxLines = 1, overflow = TextOverflow.Ellipsis)
                    }
                    Glyph("right", 15)
                }
                HorizontalDivider(color = Ink.copy(alpha = .08f))
            }
        }
    }
    removing?.let { link ->
        AlertDialog(onDismissRequest = { removing = null }, title = { Text("Remove " + linkName(link) + " from favorites?") },
            confirmButton = { TextButton({ favorites(space.favorites - link); removing = null }) { Text("Remove") } },
            dismissButton = { TextButton({ removing = null }) { Text("Cancel") } })
    }
}
