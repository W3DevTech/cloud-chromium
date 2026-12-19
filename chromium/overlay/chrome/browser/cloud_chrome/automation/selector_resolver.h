// Copyright 2026 The Cloud Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#ifndef CHROME_BROWSER_CLOUD_CHROME_AUTOMATION_SELECTOR_RESOLVER_H_
#define CHROME_BROWSER_CLOUD_CHROME_AUTOMATION_SELECTOR_RESOLVER_H_

#include <optional>
#include <string>

#include "base/containers/span.h"
#include "base/types/expected.h"
#include "chrome/browser/cloud_chrome/automation/ref_registry.h"
#include "ui/accessibility/ax_enums.mojom.h"

namespace cloud_chrome::automation {

// Resolves backend-produced semantic candidates to exactly one actionable
// ref. Visibility, hit testing, and input compatibility are facts supplied by
// the validated backend; this resolver never falls back to DOM .click().
class SelectorResolver final {
 public:
  struct Selector {
    enum class Kind {
      kRole,
      kName,
      kText,
    };

    Kind kind = Kind::kName;
    ax::mojom::Role role = ax::mojom::Role::kUnknown;
    std::string value;
  };

  struct Candidate {
    RefRegistry::Ref ref;
    ax::mojom::Role role = ax::mojom::Role::kUnknown;
    std::string name;
    std::string value;
    bool visible = false;
    bool hit_testable = false;
    bool input_compatible = false;
  };

  enum class ErrorCode {
    kNullRegistry,
    kInvalidSelector,
    kNoMatch,
    kAmbiguous,
    kRefRejected,
    kNotVisible,
    kNotHitTestable,
    kInputIncompatible,
  };

  struct Error {
    ErrorCode code;
    std::optional<RefRegistry::Error> ref_error;
    std::string message;
  };

  using Result = base::expected<RefRegistry::Binding, Error>;

  SelectorResolver() = default;
  SelectorResolver(const SelectorResolver&) = delete;
  SelectorResolver& operator=(const SelectorResolver&) = delete;
  ~SelectorResolver() = default;

  // `expected_scope` is checked immediately before returning the actionable
  // binding. A selector must match exactly one candidate.
  Result Resolve(base::span<const Candidate> candidates,
                 const Selector& selector,
                 const RefRegistry* registry,
                 const RefRegistry::Scope& expected_scope) const;
};

}  // namespace cloud_chrome::automation

#endif  // CHROME_BROWSER_CLOUD_CHROME_AUTOMATION_SELECTOR_RESOLVER_H_
