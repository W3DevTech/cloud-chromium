import SwiftUI
import UIKit

// The shared PNG is a standalone bundle resource, outside Assets.xcassets.
enum Landscape {
    static let image = Bundle.main.path(forResource: "daybreak", ofType: "png")
        .flatMap { UIImage(contentsOfFile: $0) }
}

extension Color {
    static let ink = Color(red: 0.14, green: 0.137, blue: 0.14)
    static let cream = Color(red: 1, green: 0.98, blue: 0.96)
}

extension View {
    func daybreakPill() -> some View {
        background(.white.opacity(0.86), in: Capsule())
            .overlay(Capsule().stroke(Color.ink.opacity(0.08)))
            .shadow(color: .black.opacity(0.055), radius: 8, y: 4)
    }
}

struct Sky: View {
    var body: some View {
        LinearGradient(stops: [
            .init(color: Color(red: 0.76, green: 0.83, blue: 0.97), location: 0),
            .init(color: Color(red: 1, green: 0.945, blue: 0.86), location: 0.38),
            .init(color: .cream, location: 0.65)
        ], startPoint: .top, endPoint: .bottom)
        .overlay {
            GeometryReader { proxy in
                RadialGradient(colors: [Color(red: 0.973, green: 0.808, blue: 0.788), .clear],
                               center: UnitPoint(x: 0.9, y: 0.12), startRadius: 0,
                               endRadius: min(proxy.size.width * 0.82, proxy.size.height * 0.45))
            }
        }
    }
}

func greeting(_ hour: Int) -> String {
    switch hour {
    case 5...11: return "Good morning."
    case 12...17: return "Good afternoon."
    default: return "Good evening."
    }
}

struct Daybreak: View {
    @EnvironmentObject var browser: Browser
    @Binding var panel: Panel?
    @Binding var address: String
    var editing: FocusState<Bool>.Binding
    let open: (String) -> Void
    private var space: Space { browser.library.current }

    var body: some View {
        GeometryReader { proxy in
            ScrollView {
                VStack(spacing: 0) {
                    header
                    TimelineView(.everyMinute) { time in
                        Text(greeting(Calendar.current.component(.hour, from: time.date)))
                            .font(.system(.largeTitle, design: .serif)).tracking(-1.3)
                            .multilineTextAlignment(.center).padding(.top, 24)
                    }
                    ZStack(alignment: .bottom) {
                        if let landscape = Landscape.image {
                            Image(uiImage: landscape).resizable().accessibilityHidden(true)
                                .frame(width: proxy.size.width, height: min(max(190, proxy.size.width * 0.59), 300))
                                .padding(.bottom, 26)
                        }
                        search
                    }
                    VStack(alignment: .leading, spacing: 0) {
                        favorites.padding(.top, 18)
                        Text("Continue browsing").font(.subheadline.weight(.semibold))
                            .foregroundStyle(.secondary).padding(.top, 21).padding(.bottom, 10)
                        if space.pages.allSatisfy({ $0.url == nil }) {
                            Text("Open tabs in this Space will appear here.").font(.footnote).foregroundStyle(.secondary)
                        }
                        ForEach(space.pages.indices.reversed(), id: \.self) { i in
                            if let url = space.pages[i].url {
                                Button {
                                    browser.library.current.selected = i
                                } label: {
                                    HStack(spacing: 12) {
                                        Image(systemName: "arrow.up.right")
                                        VStack(alignment: .leading, spacing: 4) {
                                            Text(Space.label(url)).font(.subheadline.weight(.semibold))
                                            Text(url.absoluteString).font(.caption).foregroundStyle(.secondary)
                                        }.lineLimit(1)
                                        Spacer()
                                        Image(systemName: "chevron.right").font(.caption)
                                    }.padding(.vertical, 12).contentShape(Rectangle())
                                }
                                Divider()
                            }
                        }
                    }.frame(maxWidth: 580, alignment: .leading).padding(.horizontal, 20)
                }
            }.scrollDismissesKeyboard(.interactively)
        }
    }

    private var header: some View {
        HStack {
            Button { panel = .spaces } label: {
                HStack(spacing: 8) {
                    Image(systemName: "square.3.layers.3d")
                    Text(space.name).lineLimit(1)
                    Image(systemName: "chevron.down").font(.caption)
                }.font(.subheadline.weight(.medium)).padding(.horizontal, 15).frame(minHeight: 44).daybreakPill()
            }.accessibilityLabel("Current Space, " + space.name)
            Spacer()
            Button { panel = .vault } label: {
                Image(systemName: "lock").frame(width: 44, height: 44).daybreakPill()
            }.accessibilityLabel("Vault")
        }.frame(maxWidth: 620).padding(.horizontal, 18).padding(.top, 6)
    }

    private var search: some View {
        HStack(spacing: 10) {
            Image(systemName: "magnifyingglass")
            TextField("Search or type a URL", text: $address,
                      prompt: Text("Search or type a URL").foregroundColor(.ink.opacity(0.68)))
                .font(.subheadline).focused(editing).submitLabel(.go)
                .textInputAutocapitalization(.never).keyboardType(.webSearch)
                .autocorrectionDisabled().onSubmit { open(address) }
            Button { open(address) } label: {
                Image(systemName: "arrow.up.right").frame(width: 44, height: 44)
            }.accessibilityLabel("Go")
        }.padding(.leading, 17).padding(.trailing, 4).frame(maxWidth: 580, minHeight: 54)
         .background(Color.cream, in: Capsule()).daybreakPill().padding(.horizontal, 18)
    }

    private var favorites: some View {
        LazyVGrid(columns: Array(repeating: GridItem(.flexible()), count: 4), spacing: 16) {
            ForEach(Array(space.favorites.enumerated()), id: \.element) { index, url in
                let label = Space.label(url)
                let colors: [Color] = [.white, .white, .ink, Color(red: 0.92, green: 0.31, blue: 0.39)]
                Button { open(url.absoluteString) } label: {
                    VStack(spacing: 6) {
                        Text(url == Space.startLinks.first ? "◆" : String(label.prefix(1)).uppercased())
                            .font(.system(.title3, design: .serif).bold())
                            .foregroundStyle(index % 4 == 0 ? Color(red: 0.18, green: 0.46, blue: 0.34) : index % 4 == 1 ? Color.ink : Color.white)
                            .frame(width: 42, height: 42)
                            .background(colors[index % 4], in: RoundedRectangle(cornerRadius: 14))
                            .shadow(color: .black.opacity(0.07), radius: 3, y: 1)
                        Text(label).font(.caption).lineLimit(1)
                    }
                }.accessibilityLabel(label)
                 .contextMenu {
                     Button("Remove favorite", role: .destructive) { browser.library.current.toggleFavorite(url) }
                 }
            }
        }
    }
}
