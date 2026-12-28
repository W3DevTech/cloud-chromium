import SwiftUI
import WebKit

@main struct CloudChromiumApp: App {
    @StateObject private var browser = Browser()
    @StateObject private var phone = Phone()
    var body: some Scene {
        WindowGroup { Home().environmentObject(browser).environmentObject(phone).tint(.ink).preferredColorScheme(.light) }
    }
}

struct WebPage: UIViewRepresentable {
    let view: WKWebView
    func makeUIView(context: Context) -> WKWebView { view }
    func updateUIView(_ uiView: WKWebView, context: Context) {}
}

enum Panel: String, Identifiable {
    case spaces = "Spaces", agents = "Agents", machines = "Machines", vault = "Vault", tabs = "Tabs"
    var id: String { rawValue }
}

struct Home: View {
    @EnvironmentObject var browser: Browser
    @State private var panel: Panel?
    @State private var name = ""
    @State private var isolated = false
    @State private var address = ""
    @State private var filter = ""
    @State private var invalid = false
    @FocusState private var editing: Bool
    private var space: Space { browser.library.current }
    private var page: Page { browser.library.page }

    var body: some View {
        VStack(spacing: 0) {
            if invalid { Text("Enter a web address or search.").foregroundStyle(.red) }
            if let url = page.url {
                browsing(url)
            } else {
                Daybreak(panel: $panel, address: $address, editing: $editing, open: go)
            }
            dock
        }
        .background(Sky().ignoresSafeArea())
        .foregroundStyle(Color.ink)
        .onChange(of: page.id, initial: true) { _, _ in
            editing = false
            invalid = false
            address = page.url?.absoluteString ?? ""
        }
        .onChange(of: page.url) { _, url in if !editing { address = url?.absoluteString ?? "" } }
        .onChange(of: editing) { _, focused in
            if !focused, let url = page.url { address = url.absoluteString }
        }
        .sheet(item: $panel, onDismiss: { filter = "" }) { item in
            VStack(spacing: 0) {
                HStack {
                    Text(item.rawValue).font(.system(.largeTitle, design: .serif))
                    Spacer()
                    Button { panel = nil } label: {
                        Image(systemName: "xmark").frame(width: 44, height: 44)
                    }.accessibilityLabel("Close")
                }.padding(.horizontal, 20).padding(.top, 22)
                switch item {
                case .spaces: spaces
                case .tabs: tabs
                case .agents: Connected(index: 2, url: page.url)
                case .machines: Connected(index: 3, url: page.url)
                case .vault: Connected(index: 4, url: page.url)
                }
            }
            .scrollContentBackground(.hidden)
            .background(Color.cream)
            .presentationDetents([.medium, .large])
            .presentationDragIndicator(.visible)
            .presentationCornerRadius(30)
            .preferredColorScheme(.light)
        }
    }

    private func go(_ input: String) {
        guard let url = destination(input) else { invalid = true; return }
        invalid = false
        editing = false
        browser.web().load(URLRequest(url: url))
    }

    private var dock: some View {
        HStack {
            control("Spaces", "square.3.layers.3d") { panel = .spaces }
            Spacer()
            control("Agents", "sparkle") { panel = .agents }
            Spacer()
            Button {
                browser.library.open()
            } label: {
                Image(systemName: "plus").foregroundStyle(.white).frame(width: 44, height: 44)
                    .background(Color.ink, in: Circle())
            }.accessibilityLabel("New tab")
            Spacer()
            control("Machines", "desktopcomputer") { panel = .machines }
            Spacer()
            Button { panel = .tabs } label: {
                Text(space.pages.count > 99 ? "+" : String(space.pages.count))
                    .font(.caption.bold()).frame(minWidth: 21, minHeight: 21)
                    .overlay(RoundedRectangle(cornerRadius: 6).stroke(lineWidth: 1.7))
                    .frame(width: 44, height: 44)
            }.accessibilityLabel("Tabs").accessibilityValue(String(space.pages.count))
        }.font(.title3).padding(.horizontal, 12).padding(.vertical, 5)
         .frame(maxWidth: 520).daybreakPill().padding(.horizontal, 16).padding(.vertical, 8)
    }

    private func control(_ label: String, _ symbol: String, _ action: @escaping () -> Void) -> some View {
        Button(action: action) {
            Image(systemName: symbol).frame(width: 44, height: 44).contentShape(Rectangle())
        }.accessibilityLabel(label)
    }

    private func browsing(_ url: URL) -> some View {
        VStack(spacing: 0) {
            TextField("Search or type a URL", text: $address)
                .textInputAutocapitalization(.never).keyboardType(.webSearch)
                .autocorrectionDisabled().focused($editing).submitLabel(.go)
                .onSubmit { go(address) }
                .padding(14).daybreakPill().padding(10)
            WebPage(view: browser.web()).id(page.id)
            HStack {
                control("Back", "chevron.left") { browser.web().goBack() }
                Spacer()
                control("Forward", "chevron.right") { browser.web().goForward() }
                Spacer()
                control("Reload", "arrow.clockwise") { browser.web().reload() }
                Spacer()
                let saved = space.favorites.contains(url)
                control(saved ? "Remove favorite" : "Add favorite", saved ? "star.fill" : "star") {
                    browser.library.current.toggleFavorite(url)
                }
                Spacer()
                control("Send link", "paperplane") { panel = .machines }
            }.padding(.horizontal, 18)
        }
    }

    private var tabs: some View {
        List {
            TextField("Find a tab", text: $filter)
            Button("New tab") { browser.library.open(); panel = nil }
            ForEach(space.pages.indices, id: \.self) { i in
                let label = space.pages[i].url?.absoluteString ?? "New tab"
                if filter.isEmpty || label.localizedCaseInsensitiveContains(filter) {
                    Button(label) {
                        browser.library.current.selected = i
                        panel = nil
                    }.swipeActions { Button("Close", role: .destructive) { browser.close(i) } }
                }
            }
        }
    }

    private var spaces: some View {
        Form {
            ForEach(browser.library.spaces.indices, id: \.self) { index in
                let item = browser.library.spaces[index]
                let owner = browser.library.spaces.first { $0.profile == item.profile }
                Button {
                    browser.library.active = index
                    panel = nil
                } label: {
                    VStack(alignment: .leading) {
                        Text(item.name).font(.headline)
                        let count = item.pages.count == 1 ? "1 tab" : "\(item.pages.count) tabs"
                            Text(count + " · Profile · " + (owner?.name ?? item.name)).font(.caption)
                    }
                }
            }
            Section("New Space") {
                TextField("Space name", text: $name)
                Toggle("Use a separate profile", isOn: $isolated)
                let clean = name.trimmingCharacters(in: .whitespacesAndNewlines)
                Button("Create Space") {
                    browser.library.add(clean, isolated: isolated)
                    name = ""
                    isolated = false
                    panel = nil
                }.disabled(clean.isEmpty || clean.count > 50 || browser.library.spaces.contains { $0.name.lowercased() == clean.lowercased() })
            }
        }
    }
}
