import SwiftUI
import CryptoKit
import LocalAuthentication
import Security

struct Invitation {
    let host: String
    let token: String
    init?(_ raw: String) {
        let input = raw.trimmingCharacters(in: .whitespacesAndNewlines)
        let pattern = #"^cloudchromium-mobile:([a-z0-9-]+[.][a-z0-9-]+[.]ts[.]net)#([a-f0-9]{48})$"#
        guard input.range(of: pattern, options: .regularExpression) != nil else { return nil }
        let parts = input.dropFirst("cloudchromium-mobile:".count).split(separator: "#")
        host = String(parts[0])
        token = String(parts[1])
    }
}

private struct Pairing: Codable {
    let host: String
    let token: String
    let key: Data?

    private static let query: [String: Any] = [
        kSecClass as String: kSecClassGenericPassword,
        kSecAttrService as String: "app.cloudchromium.mobile",
        kSecAttrAccount as String: "companion-v1"
    ]

    static func load() -> Pairing? {
        var request = query
        request[kSecReturnData as String] = true
        var item: CFTypeRef?
        guard SecItemCopyMatching(request as CFDictionary, &item) == errSecSuccess,
              let data = item as? Data else { return nil }
        return try? JSONDecoder().decode(Pairing.self, from: data)
    }

    static func erase() throws {
        let result = SecItemDelete(query as CFDictionary)
        guard result == errSecSuccess || result == errSecItemNotFound else { throw URLError(.noPermissionsToReadFile) }
    }

    func save() throws {
        var request = Self.query
        request[kSecAttrAccessible as String] = kSecAttrAccessibleWhenUnlockedThisDeviceOnly
        request[kSecValueData as String] = try JSONEncoder().encode(self)
        guard SecItemAdd(request as CFDictionary, nil) == errSecSuccess else { throw URLError(.cannotCreateFile) }
    }
}

private final class NoRedirect: NSObject, URLSessionTaskDelegate {
    func urlSession(_ session: URLSession, task: URLSessionTask,
                    willPerformHTTPRedirection response: HTTPURLResponse,
                    newRequest request: URLRequest,
                    completionHandler: @escaping (URLRequest?) -> Void) {
        completionHandler(nil)
    }
}

struct PhoneState: Decodable {
    struct Agent: Decodable, Identifiable {
        let id, task, client: String
    }
    struct Ask: Decodable, Identifiable {
        let id, site, task, profile: String
        let challenge: String?
    }
    let agents: [Agent]
    let asks: [Ask]
}

@MainActor final class Phone: ObservableObject {
    @Published private var pairing = Pairing.load()
    @Published private(set) var status: PhoneState?
    @Published private(set) var busy = false
    @Published var note = ""
    var host: String? { pairing?.host }
    private let session = URLSession(configuration: .ephemeral, delegate: NoRedirect(), delegateQueue: nil)

    private func post(_ host: String, _ token: String, _ body: [String: String]) async throws -> Data {
        guard let url = URL(string: "https://\(host):7844/mobile/v1") else { throw URLError(.badURL) }
        var request = URLRequest(url: url, timeoutInterval: 15)
        request.httpMethod = "POST"
        request.setValue("Bearer " + token, forHTTPHeaderField: "Authorization")
        request.setValue("application/json", forHTTPHeaderField: "Content-Type")
        request.httpBody = try JSONEncoder().encode(body)
        let (data, response) = try await session.data(for: request)
        guard (response as? HTTPURLResponse)?.statusCode == 200 else { throw URLError(.badServerResponse) }
        return data
    }

    private func generateKey() -> SecureEnclave.P256.Signing.PrivateKey? {
        guard SecureEnclave.isAvailable, LAContext().canEvaluatePolicy(.deviceOwnerAuthenticationWithBiometrics, error: nil),
              let access = SecAccessControlCreateWithFlags(nil, kSecAttrAccessibleWhenUnlockedThisDeviceOnly,
                                                          [.privateKeyUsage, .biometryCurrentSet], nil)
        else { return nil }
        return try? SecureEnclave.P256.Signing.PrivateKey(accessControl: access)
    }

    func pair(_ invite: Invitation) async {
        guard !busy, pairing == nil else { return }
        busy = true
        defer { busy = false }
        do {
            let key = generateKey()
            var body = ["op": "pair"]
            body["key"] = key?.publicKey.x963Representation.base64EncodedString()
            let data = try await post(invite.host, invite.token, body)
            guard let token = try JSONDecoder().decode([String: String].self, from: data)["token"] else {
                throw URLError(.badServerResponse)
            }
            let saved = Pairing(host: invite.host, token: token, key: key?.dataRepresentation)
            try saved.save()
            pairing = saved
            note = key == nil ? "Paired without biometric approvals." : "Paired."
        } catch { note = "Unable to pair. Check Tailscale and use a fresh invitation." }
    }

    func request(_ op: String, id: String? = nil, url: URL? = nil, challenge: String? = nil) async {
        guard !busy, let saved = pairing else { return }
        busy = true
        note = ""
        defer { busy = false }
        do {
            var body = ["op": op]
            body["id"] = id
            body["url"] = url?.absoluteString
            if op == "allow" {
                guard let challenge, let key = saved.key else { throw URLError(.userAuthenticationRequired) }
                let context = LAContext()
                context.localizedReason = "Approve one saved login on \(saved.host)"
                defer { context.invalidate() }
                let signer = try SecureEnclave.P256.Signing.PrivateKey(dataRepresentation: key, authenticationContext: context)
                body["proof"] = try signer.signature(for: Data(challenge.utf8)).derRepresentation.base64EncodedString()
            }
            let data = try await post(saved.host, saved.token, body)
            status = nil
            switch op {
            case "status": status = try JSONDecoder().decode(PhoneState.self, from: data)
            case "stop": note = "Agent stopped."
            case "allow": note = "Decision sent. Check the computer for any further unlock."
            case "deny": note = "Declined."
            case "send": note = "Link sent."
            case "forget": try Pairing.erase(); pairing = nil; note = "Disconnected."
            default: break
            }
        } catch {
            status = nil
            note = "Request unavailable or cancelled. Check Tailscale and refresh."
        }
    }

    func forgetLocally() {
        do {
            try Pairing.erase()
            pairing = nil
            status = nil
            note = "Stop the desktop companion to revoke access."
        } catch { note = "Unable to remove the pairing from Keychain." }
    }
}

struct Connected: View {
    @EnvironmentObject var phone: Phone
    let index: Int
    let url: URL?
    @State private var invite = ""

    var body: some View {
        List {
            if let host = phone.host {
                Text(host).font(.headline)
                if index == 3 {
                    if let url {
                        Text(url.absoluteString)
                        Button("Send this link") { Task { await phone.request("send", url: url) } }
                    }
                    Button("Disconnect", role: .destructive) { Task { await phone.request("forget") } }
                    Button("Forget locally") { phone.forgetLocally() }
                } else {
                    Button("Refresh") { Task { await phone.request("status") } }
                    if let state = phone.status {
                        if index == 2 {
                            if state.agents.isEmpty { Text("No active agents.") }
                            ForEach(state.agents) { agent in
                                Section {
                                    Text(agent.client).font(.headline)
                                    Text("Task · " + agent.task)
                                    Button("Stop agent", role: .destructive) {
                                        Task { await phone.request("stop", id: agent.id) }
                                    }
                                }
                            }
                        } else {
                            if state.asks.isEmpty { Text("No pending saved logins.") }
                            ForEach(state.asks) { ask in
                                Section {
                                    Text(ask.site).font(.headline)
                                    Text("Profile · " + ask.profile)
                                    Text("Task · " + ask.task)
                                    Button("Allow once") {
                                        Task { await phone.request("allow", id: ask.id, challenge: ask.challenge) }
                                    }.disabled(ask.challenge == nil)
                                    Button("Decline", role: .destructive) {
                                        Task { await phone.request("deny", id: ask.id) }
                                    }
                                }
                            }
                        }
                    }
                }
            } else {
                Text("Connect a Linux computer over Tailscale from Machines.")
                if index == 3 {
                    SecureField("Private invitation", text: $invite).textInputAutocapitalization(.never)
                    if let parsed = Invitation(invite) {
                        Text(parsed.host)
                        Button("Pair computer") {
                            invite = ""
                            Task { await phone.pair(parsed) }
                        }
                    }
                }
            }
            if phone.busy { ProgressView() }
            if !phone.note.isEmpty { Text(phone.note) }
        }.disabled(phone.busy)
         .task { if index != 3 && phone.host != nil { await phone.request("status") } }
    }
}
