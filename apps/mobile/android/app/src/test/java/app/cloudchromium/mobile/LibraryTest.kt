package app.cloudchromium.mobile

import org.junit.Assert.*
import org.junit.Test

class LibraryTest {
    @Test fun daybreak() {
        assertEquals("Good morning.", greeting(8))
        assertEquals("Good afternoon.", greeting(14))
        assertEquals("Good evening.", greeting(21))
        val first = Space("Home", "common").copy(favorites = emptyList())
        assertTrue(first.open().close(0).favorites.isEmpty())
        assertEquals(4, Space("Other", "common").favorites.size)
    }
    @Test fun invitationsStayPrivate() {
        val invite = "cloudchromium-mobile:linux.tail.ts.net#" + "f".repeat(48)
        assertEquals("linux.tail.ts.net", invitation(invite)?.first)
        assertNull(invitation(invite.replace("ts.net", "ts.net.example.org")))
        assertNull(target("open $invite"))
    }
    @Test fun destinations() {
        assertEquals("https://example.com", target("example.com"))
        assertTrue(target("two words")!!.endsWith("two+words"))
        for (bad in listOf("paste cloudchromium-pair:secret", "file:///data", "javascript:alert(1)", "https://x@y.com", "content://app", "")) assertNull(target(bad))
    }
    @Test fun tabsKeepSelectionAndProfile() {
        val s = Space("Home", "personal").open("https://example.org")
        assertEquals(s.current, s.close(0).current)
        val empty = s.close(1).close(0)
        assertEquals("", empty.current.url)
        assertEquals("personal", empty.profile)
        assertNotEquals(s.tabs[0].id, empty.current.id)
    }
}
