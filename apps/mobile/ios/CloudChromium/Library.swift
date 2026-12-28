import Foundation
import WebKit

func destination(_ input: String) -> URL? {
    let value = input.trimmingCharacters(in: .whitespacesAndNewlines)
    guard !value.isEmpty, value.utf8.count <= 8192,
          value.rangeOfCharacter(from: .controlCharacters) == nil,
          !value.lowercased().contains("cloudchromium-pair:"),
          !value.lowercased().contains("cloudchromium-mobile:") else { return nil }
    let scheme = value.range(of: "^[A-Za-z][A-Za-z0-9+.-]*:", options: .regularExpression) != nil
    if !scheme && (value.contains(" ") || !value.contains(".")) {
        var search = URLComponents(string: "https://www.google.com/search")!
        search.queryItems = [URLQueryItem(name: "q", value: value)]
        return search.url
    }
    guard let url = URL(string: scheme ? value : "https://" + value),
          ["https", "http"].contains(url.scheme?.lowercased() ?? ""),
          url.host?.isEmpty == false, url.user == nil, url.password == nil else { return nil }
    return url
}

struct Page: Codable, Identifiable {
    var id = UUID()
    var url: URL?
}
struct Space: Codable, Identifiable {
    var id = UUID()
    var name: String
    var profile = UUID()
    var pages = [Page()]
    var selected = 0
    // Existing libraries predate editable shortcuts. An empty list is intentional.
    private(set) var savedLinks: [URL]?
    var favorites: [URL] { savedLinks ?? Self.startLinks }
    static let startLinks = ["https://maps.google.com/", "https://www.notion.so/",
                             "https://www.figma.com/", "https://kyoto.travel/"].compactMap { URL(string: $0) }
    static func label(_ url: URL) -> String {
        if let i = startLinks.firstIndex(of: url) { return ["Maps", "Notion", "Figma", "Kyoto"][i] }
        return url.host?.replacingOccurrences(of: "www.", with: "") ?? url.absoluteString
    }
    mutating func toggleFavorite(_ url: URL) {
        savedLinks = favorites.contains(url) ? favorites.filter { $0 != url } : favorites + [url]
    }

    mutating func close(_ index: Int) {
        pages.remove(at: index)
        if pages.isEmpty { pages = [Page()] }
        selected = index < selected ? selected - 1 : min(selected, pages.count - 1)
    }
}
struct Library: Codable {
    var spaces = [Space(name: "Personal")]
    var active = 0
    var current: Space {
        get { spaces[active] }
        set { spaces[active] = newValue }
    }
    var page: Page { current.pages[current.selected] }
    mutating func open(_ url: URL? = nil) {
        current.pages.append(Page(url: url))
        current.selected = current.pages.count - 1
    }
    mutating func add(_ name: String, isolated: Bool) {
        spaces.append(Space(name: name, profile: isolated ? UUID() : current.profile))
        active = spaces.count - 1
    }
}

@MainActor final class Browser: NSObject, ObservableObject, WKNavigationDelegate {
    @Published var library: Library {
        didSet {
            if let data = try? JSONEncoder().encode(library) {
                UserDefaults.standard.set(data, forKey: "library")
            }
        }
    }
    private var views = [UUID: WKWebView]()
    private var observations = [UUID: NSKeyValueObservation]()
    private var stores = [UUID: WKWebsiteDataStore]()

    override init() {
        let saved = UserDefaults.standard.data(forKey: "library")
        library = saved.flatMap { try? JSONDecoder().decode(Library.self, from: $0) } ?? Library()
        super.init()
    }

    func web() -> WKWebView {
        let page = library.page
        if let view = views[page.id] { return view }
        let config = WKWebViewConfiguration()
        let profile = library.current.profile
        let store = stores[profile] ?? WKWebsiteDataStore(forIdentifier: profile)
        stores[profile] = store
        config.websiteDataStore = store
        let view = WKWebView(frame: .zero, configuration: config)
        view.navigationDelegate = self
        view.allowsBackForwardNavigationGestures = true
        views[page.id] = view
        observations[page.id] = view.observe(\.url, options: [.new]) { [weak self] view, _ in
            Task { @MainActor in
                guard let self, let url = view.url, destination(url.absoluteString) != nil else { return }
                for i in self.library.spaces.indices {
                    if let j = self.library.spaces[i].pages.firstIndex(where: { $0.id == page.id }) {
                        self.library.spaces[i].pages[j].url = url
                        break
                    }
                }
            }
        }
        if let url = page.url { view.load(URLRequest(url: url)) }
        return view
    }

    func close(_ index: Int) {
        let id = library.current.pages[index].id
        observations.removeValue(forKey: id)?.invalidate()
        views.removeValue(forKey: id)?.stopLoading()
        library.current.close(index)
    }

    func webView(_ webView: WKWebView, decidePolicyFor action: WKNavigationAction,
                 decisionHandler: @escaping (WKNavigationActionPolicy) -> Void) {
        guard let url = action.request.url, ["http", "https"].contains(url.scheme ?? ""),
              url.user == nil, url.password == nil else { decisionHandler(.cancel); return }
        if action.targetFrame == nil {
            if webView === views[library.page.id] { library.open(url) }
            decisionHandler(.cancel)
        } else { decisionHandler(.allow) }
    }
}
