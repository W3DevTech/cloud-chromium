package app.cloudchromium.mobile

import java.net.URI
import java.net.URLEncoder
import java.util.UUID

fun target(input: String): String? {
    val value = input.trim()
    if (value.contains("cloudchromium-", ignoreCase = true) && value.contains(":")) return null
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
    val selected: Int = 0
) {
    val current get() = tabs[selected]
    fun open(url: String = "") = copy(tabs = tabs + Tab(url = url), selected = tabs.size)
    fun close(index: Int): Space {
        val remaining = tabs.filterIndexed { i, _ -> i != index }
        if (remaining.isEmpty()) return copy(tabs = listOf(Tab()), selected = 0)
        return copy(tabs = remaining, selected = if (index < selected) selected - 1 else minOf(selected, remaining.lastIndex))
    }
}
