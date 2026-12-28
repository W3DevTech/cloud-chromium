# CloudChromium Mobile

The native clients live together here. Each platform owns its build and tests.

| Path | Contents |
| --- | --- |
| [ios](ios/) | SwiftUI and WebKit app, unit tests, UI tests and share extension |
| [android](android/) | Kotlin and Jetpack Compose app with Android WebView |
| [shared](shared/) | Mobile assets, icons, design tokens and synthetic test fixtures |
| [scripts](scripts/) | Tooling used by both mobile builds |
| [../../packages/contracts](../../packages/contracts/) | Protocol definitions shared with the desktop and services |

Keep native build files in each platform directory. The mobile clients do not need to join the Bun workspace.

## Design and development

Open [the interactive concept](docs/concept.html) in a browser to explore the two example flows. It uses sample data and simulates device actions.

See [architecture](docs/ARCHITECTURE.md), [development](docs/DEVELOPMENT.md) and [release checks](docs/RELEASING.md).
