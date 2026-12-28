import SwiftUI
import WebKit

@main struct CloudChromiumApp: App {
    @StateObject private var browser = Browser()
    var body: some Scene {
        WindowGroup { Home().environmentObject(browser).tint(Color(red: 0.40, green: 0.26, blue: 0.78)) }
    }
}

struct WebPage: UIViewRepresentable {
    let view: WKWebView
    func makeUIView(context: Context) -> WKWebView { view }
    func updateUIView(_ uiView: WKWebView, context: Context) {}
}

struct Home: View {
    @EnvironmentObject var browser: Browser
    @State private var section = 0
    @State private var tabs = false
    @State private var name = ""
    @State private var isolated = false
    @State private var address = ""
    @State private var invalid = false
    @FocusState private var editing: Bool
    private var space: Space { browser.library.current }
    private var page: Page { browser.library.page }

    var body: some View {
        TabView(selection: $section) {
            NavigationStack {
                VStack(spacing: 8) {
                    HStack {
                        TextField("Search or enter address", text: $address)
                            .textFieldStyle(.roundedBorder).textInputAutocapitalization(.never)
                            .keyboardType(.webSearch).autocorrectionDisabled().focused($editing)
                            .submitLabel(.go).onSubmit {
                                guard let url = destination(address) else { invalid = true; return }
                                invalid = false
                                browser.web().load(URLRequest(url: url))
                            }
                        Button("Tabs \(space.pages.count)") { tabs = true }
                    }.padding(.horizontal)
                    if invalid { Text("Enter a web address or search.").foregroundStyle(.red) }
                    if page.url == nil {
                        List {
                            Section("Continue") {
                                ForEach(space.pages.indices, id: \.self) { i in
                                    if let url = space.pages[i].url {
                                        Button(url.absoluteString) { browser.library.current.selected = i }
                                    }
                                }
                                Button("Manage Spaces") { section = 1 }
                            }
                        }
                    } else {
                        WebPage(view: browser.web()).id(page.id)
                        HStack {
                            Button("Back", systemImage: "chevron.left") { browser.web().goBack() }
                            Spacer()
                            Button("Forward", systemImage: "chevron.right") { browser.web().goForward() }
                            Spacer()
                            Button("Reload", systemImage: "arrow.clockwise") { browser.web().reload() }
                            Spacer()
                            Button("New tab", systemImage: "plus") { browser.library.open() }
                            Spacer()
                            Button("Send link", systemImage: "paperplane") { section = 3 }
                        }.labelStyle(.iconOnly).padding(.horizontal, 24).padding(.vertical, 8)
                    }
                }.navigationTitle(page.url == nil ? space.name : "")
                 .navigationBarTitleDisplayMode(page.url == nil ? .large : .inline)
                 .toolbar(page.url == nil ? .visible : .hidden, for: .navigationBar)
                 .onChange(of: page.id, initial: true) { _, _ in
                     editing = false
                     invalid = false
                     address = page.url?.absoluteString ?? ""
                 }
                 .onChange(of: page.url) { _, url in if !editing { address = url?.absoluteString ?? "" } }
                 .onChange(of: editing) { _, focused in if !focused { address = page.url?.absoluteString ?? "" } }
                 .sheet(isPresented: $tabs) {
                     NavigationStack {
                         List {
                             Button("New tab") { browser.library.open(); tabs = false }
                             ForEach(space.pages.indices, id: \.self) { i in
                                 Button(space.pages[i].url?.absoluteString ?? "New tab") {
                                     browser.library.current.selected = i
                                     tabs = false
                                 }.swipeActions { Button("Close", role: .destructive) { browser.close(i) } }
                             }
                         }.navigationTitle("Tabs · " + space.name)
                     }
                 }
            }.tabItem { Label("Browser", systemImage: "globe") }.tag(0)
            NavigationStack {
                Form {
                    ForEach(browser.library.spaces.indices, id: \.self) { index in
                        let item = browser.library.spaces[index]
                        let owner = browser.library.spaces.first { $0.profile == item.profile }
                        Button {
                            browser.library.active = index
                            section = 0
                        } label: {
                            VStack(alignment: .leading) {
                                Text(item.name).font(.headline)
                                Text("\(item.pages.count) tabs · Profile · \(owner?.name ?? item.name)").font(.caption)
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
                            section = 0
                        }.disabled(clean.isEmpty || clean.count > 50 || browser.library.spaces.contains { $0.name.lowercased() == clean.lowercased() })
                    }
                }.navigationTitle("Spaces")
            }.tabItem { Label("Spaces", systemImage: "square.stack") }.tag(1)
            ForEach(2...4, id: \.self) { i in
                let title = ["Agents", "Machines", "Vault"][i - 2]
                NavigationStack {
                    Connected(index: i, url: page.url).navigationTitle(title)
                }.tabItem { Label(title, systemImage: ["person.2", "desktopcomputer", "lock"][i - 2]) }.tag(i)
            }
        }
    }
}

struct Connected: View {
    let index: Int
    let url: URL?
    var body: some View { Text("Connect a Linux computer to continue.") }
}
