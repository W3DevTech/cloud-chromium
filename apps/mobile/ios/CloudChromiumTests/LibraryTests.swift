import UIKit
import XCTest
import WebKit
@testable import CloudChromium

final class LibraryTests: XCTestCase {
    @MainActor func testLandscapeResource() throws {
        let image = try XCTUnwrap(Landscape.image)
        XCTAssertEqual(image.cgImage?.width, 1080)
        XCTAssertEqual(image.cgImage?.height, 690)
    }

    func testDaybreak() throws {
        XCTAssertEqual(greeting(8), "Good morning.")
        XCTAssertEqual(greeting(14), "Good afternoon.")
        XCTAssertEqual(greeting(21), "Good evening.")
        var library = Library()
        for url in Space.startLinks { library.current.toggleFavorite(url) }
        let saved = try JSONEncoder().encode(library)
        XCTAssertTrue(try JSONDecoder().decode(Library.self, from: saved).current.favorites.isEmpty)
        library.add("Work", isolated: false)
        XCTAssertEqual(library.current.favorites, Space.startLinks)
    }

    func testInvitations() {
        let invite = "cloudchromium-mobile:linux.tail.ts.net#" + String(repeating: "f", count: 48)
        XCTAssertEqual(Invitation(invite)?.host, "linux.tail.ts.net")
        XCTAssertNil(Invitation(invite + "x"))
        XCTAssertNil(destination("open " + invite))
    }
    func testAddresses() {
        XCTAssertEqual(destination("example.org")?.host, "example.org")
        XCTAssertEqual(destination("two words")?.host, "www.google.com")
        for value in ["javascript:alert(1)", "file:///etc", "https://a@b", "cloudchromium-pair:secret", ""] {
            XCTAssertNil(destination(value))
        }
    }

    func testRestore() throws {
        var library = Library()
        library.open(URL(string: "https://example.org"))
        library.current.close(0)
        let copy = try JSONDecoder().decode(Library.self, from: JSONEncoder().encode(library))
        XCTAssertEqual(copy.page.url?.host, "example.org")
        library.current.close(0)
        XCTAssertNil(library.page.url)
    }

    @MainActor func testProfiles() {
        let browser = Browser()
        let previous = browser.library
        defer { browser.library = previous }
        let first = browser.web().configuration.websiteDataStore
        browser.library.add("Shared", isolated: false)
        XCTAssertTrue(first === browser.web().configuration.websiteDataStore)
        browser.library.add("Other", isolated: true)
        XCTAssertFalse(first === browser.web().configuration.websiteDataStore)
    }
}
