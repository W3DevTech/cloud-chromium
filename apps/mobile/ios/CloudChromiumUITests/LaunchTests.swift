import XCTest

final class LaunchTests: XCTestCase {
    @MainActor func testOfflineBrowser() {
        let app = XCUIApplication()
        app.launch()
        XCTAssertTrue(app.textFields["Search or enter address"].waitForExistence(timeout: 15))
        app.tabBars.buttons["Spaces"].tap()
        XCTAssertTrue(app.textFields["Space name"].waitForExistence(timeout: 5))
    }
}
