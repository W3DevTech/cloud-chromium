import XCTest

final class LaunchTests: XCTestCase {
    @MainActor func testOfflineBrowser() {
        let app = XCUIApplication()
        app.launch()
        XCTAssertTrue(app.staticTexts["Continue browsing"].waitForExistence(timeout: 15))
        XCTAssertTrue(app.buttons["Vault"].isHittable)
        XCTAssertTrue(app.buttons["Maps"].isHittable)
        capture("Daybreak")
        app.buttons["Spaces"].tap()
        XCTAssertTrue(app.textFields["Space name"].waitForExistence(timeout: 5))
        capture("Spaces")
        app.buttons["Close"].firstMatch.tap()
        XCTAssertTrue(app.buttons["Tabs"].waitForExistence(timeout: 5))
        app.buttons["Tabs"].tap()
        XCTAssertTrue(app.textFields["Find a tab"].waitForExistence(timeout: 5))
    }

    @MainActor private func capture(_ name: String) {
        let attachment = XCTAttachment(screenshot: XCUIScreen.main.screenshot())
        attachment.name = name
        attachment.lifetime = .keepAlways
        add(attachment)
    }
}
