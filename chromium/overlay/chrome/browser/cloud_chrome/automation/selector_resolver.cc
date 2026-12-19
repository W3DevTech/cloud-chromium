// Copyright 2026 The Cloud Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "chrome/browser/cloud_chrome/automation/selector_resolver.h"

#include <vector>

namespace cloud_chrome::automation {

namespace {

SelectorResolver::Error InvalidSelectorError() {
  return {.code = SelectorResolver::ErrorCode::kInvalidSelector,
          .message = "selector requires a role or non-empty text value"};
}

bool Matches(const SelectorResolver::Candidate& candidate,
             const SelectorResolver::Selector& selector) {
  switch (selector.kind) {
    case SelectorResolver::Selector::Kind::kRole:
      return candidate.role == selector.role &&
             (selector.value.empty() || candidate.name == selector.value);
    case SelectorResolver::Selector::Kind::kName:
      return candidate.name == selector.value;
    case SelectorResolver::Selector::Kind::kText:
      return candidate.name.find(selector.value) != std::string::npos ||
             candidate.value.find(selector.value) != std::string::npos;
  }
  return false;
}

}  // namespace

SelectorResolver::Result SelectorResolver::Resolve(
    base::span<const Candidate> candidates,
    const Selector& selector,
    const RefRegistry* registry,
    const RefRegistry::Scope& expected_scope) const {
  if (!registry) {
    return base::unexpected(
        Error{.code = ErrorCode::kNullRegistry,
              .message = "selector resolution requires a ref registry"});
  }
  if ((selector.kind != Selector::Kind::kRole && selector.value.empty()) ||
      (selector.kind == Selector::Kind::kRole &&
       selector.role == ax::mojom::Role::kUnknown)) {
    return base::unexpected(InvalidSelectorError());
  }

  std::vector<const Candidate*> matches;
  for (const Candidate& candidate : candidates) {
    if (Matches(candidate, selector)) {
      matches.push_back(&candidate);
    }
  }
  if (matches.empty()) {
    return base::unexpected(
        Error{.code = ErrorCode::kNoMatch,
              .message = "selector did not match an AX candidate"});
  }
  if (matches.size() != 1) {
    return base::unexpected(
        Error{.code = ErrorCode::kAmbiguous,
              .message = "selector matched more than one AX candidate"});
  }

  const Candidate& candidate = *matches.front();
  RefRegistry::ResolveResult resolved =
      registry->ResolveInScope(candidate.ref, expected_scope);
  if (!resolved.has_value()) {
    return base::unexpected(
        Error{.code = ErrorCode::kRefRejected,
              .ref_error = resolved.error(),
              .message = "selector candidate ref is stale or out of scope"});
  }
  if (!candidate.visible) {
    return base::unexpected(
        Error{.code = ErrorCode::kNotVisible,
              .message = "selector candidate is not visible"});
  }
  if (!candidate.hit_testable) {
    return base::unexpected(
        Error{.code = ErrorCode::kNotHitTestable,
              .message = "selector candidate is not hit-testable"});
  }
  if (!candidate.input_compatible) {
    return base::unexpected(
        Error{.code = ErrorCode::kInputIncompatible,
              .message = "selector candidate does not support this input"});
  }
  return *resolved;
}

}  // namespace cloud_chrome::automation
