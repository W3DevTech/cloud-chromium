package app.cloudchromium.mobile

import java.net.URI
import java.net.URLEncoder
import java.util.UUID

fun target(input: String): String? {
    val value = input.trim()
    if (Regex("cloudchromium-(pair|mobile):", RegexOption.IGNORE_CASE).containsMatchIn(value)) return null
    if (value.isBlank() || value.any(Char::isISOControl) || value.length > 8192) return null
    val scheme = Regex("^[A-Za-z][A-Za-z0-9+.-]*:").containsMatchIn(value)
    if (!scheme && (" " in value || "." !in value)) {
        return "https://www.google.com/search?q=" + URLEncoder.encode(value, "UTF-8")
    }
    val uri = runCatching { URI(if (scheme) value else "https://$value") }.getOrNull() ?: return null
    if (uri.scheme.lowercase() !in listOf("https", "http") || uri.host == null || uri.userInfo != null) return null
    return uri.toASCIIString()
}

data class Tab(val id: String = UUID.randomUUID().toString(), val url: String = "")
data class Space(
    val name: String,
    val profile: String,
    val tabs: List<Tab> = listOf(Tab()),
    val selected: Int = 0,
    val favorites: List<String> = startLinks
) {
    val current get() = tabs[selected]
    fun open(url: String = "") = copy(tabs = tabs + Tab(url = url), selected = tabs.size)
    fun close(index: Int): Space {
        val remaining = tabs.filterIndexed { i, _ -> i != index }
        if (remaining.isEmpty()) return copy(tabs = listOf(Tab()), selected = 0)
        return copy(tabs = remaining, selected = if (index < selected) selected - 1 else minOf(selected, remaining.lastIndex))
    }
}

fun invitation(input: String): Pair<String, String>? {
    val parts = Regex("""cloudchromium-mobile:([a-z0-9-]+[.][a-z0-9-]+[.]ts[.]net)#([a-f0-9]{48})""")
        .matchEntire(input.trim())?.groupValues ?: return null
    return parts[1] to parts[2]
}

val startLinks = listOf("https://maps.google.com/", "https://www.notion.so/", "https://www.figma.com/", "https://kyoto.travel/")

fun linkName(link: String): String = listOf("Maps", "Notion", "Figma", "Kyoto")
    .getOrNull(startLinks.indexOf(link)) ?: runCatching { URI(link).host.orEmpty().removePrefix("www.") }.getOrDefault(link)

fun greeting(hour: Int) = when (hour) {
    in 5..11 -> "Good morning."
    in 12..17 -> "Good afternoon."
    else -> "Good evening."
}
