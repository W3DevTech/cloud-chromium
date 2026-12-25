// Copyright 2026 The Cloud Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "chrome/browser/cloud_chrome/local_agent/agent_secrets.h"

#include <algorithm>
#include <numeric>
#include <vector>

#include "base/no_destructor.h"
#include "base/strings/string_util.h"
#include "net/base/registry_controlled_domains/registry_controlled_domain.h"

namespace cloud_chrome::local_agent {

namespace {

constexpr size_t kAnywhereLength = 8;
constexpr size_t kWordLength = 4;

bool IsWordCharacter(char c) {
  // A byte of a longer character is taken as part of a word.
  return base::IsAsciiAlphaNumeric(c) || static_cast<unsigned char>(c) >= 0x80;
}

// A text as it reads, and where each of its bytes stands in the text as it is.
struct Reading {
  std::string text;
  // One more than `text`: the end.
  std::vector<size_t> at;
};

Reading AsItIs(const std::string& raw) {
  Reading out{raw, std::vector<size_t>(raw.size() + 1)};
  std::iota(out.at.begin(), out.at.end(), 0u);
  return out;
}

// With every %XX decoded, and "+" read as a space in the way a form writes it.
// Whatever a page or a form chose to escape reads the same this way.
Reading Decoded(const std::string& raw, bool plus_is_space) {
  Reading out;
  for (size_t i = 0; i < raw.size();) {
    out.at.push_back(i);
    if (raw[i] == '%' && i + 2 < raw.size() && base::IsHexDigit(raw[i + 1]) &&
        base::IsHexDigit(raw[i + 2])) {
      out.text.push_back(static_cast<char>(base::HexDigitToInt(raw[i + 1]) * 16 +
                                           base::HexDigitToInt(raw[i + 2])));
      i += 3;
      continue;
    }
    out.text.push_back(plus_is_space && raw[i] == '+' ? ' ' : raw[i]);
    ++i;
  }
  out.at.push_back(raw.size());
  return out;
}

// Adds where `value` stands in the reading, as ranges of the text as it is.
void Find(const Reading& reading,
          const std::string& value,
          bool word,
          std::vector<std::pair<size_t, size_t>>& ranges) {
  const std::string& text = reading.text;
  for (size_t at = text.find(value); at != std::string::npos;
       at = text.find(value, at + 1)) {
    const size_t end = at + value.size();
    if (word && ((at > 0 && IsWordCharacter(text[at - 1])) ||
                 (end < text.size() && IsWordCharacter(text[end])))) {
      continue;
    }
    ranges.emplace_back(reading.at[at], reading.at[end]);
  }
}

}  // namespace

SecretHideList::SecretHideList() = default;
SecretHideList::~SecretHideList() = default;

// static
SecretHideList& SecretHideList::Get() {
  static base::NoDestructor<SecretHideList> list;
  return *list;
}

// static
std::string SecretHideList::SiteOf(const GURL& url) {
  const std::string domain =
      net::registry_controlled_domains::GetDomainAndRegistry(
          url, net::registry_controlled_domains::INCLUDE_PRIVATE_REGISTRIES);
  return domain.empty() ? std::string(url.host()) : domain;
}

void SecretHideList::Add(const std::string& profile,
                         const std::string& site,
                         const std::string& value) {
  if (value.empty()) {
    return;
  }
  List& list = lists_[{profile, site}];
  if (list.values.contains(value)) {
    return;
  }
  if (list.values.size() >= kMaxValues ||
      list.bytes + value.size() > kMaxBytes) {
    list.full = true;
    return;
  }
  list.values.insert(value);
  list.bytes += value.size();
}

void SecretHideList::MarkFull(const std::string& profile,
                              const std::string& site) {
  lists_[{profile, site}].full = true;
}

bool SecretHideList::IsFull(const std::string& profile,
                            const std::string& site) const {
  const auto found = lists_.find({profile, site});
  return found != lists_.end() && found->second.full;
}

void SecretHideList::Erase(const std::string& profile) {
  std::erase_if(lists_, [&](const auto& entry) {
    return entry.first.first == profile;
  });
}

void SecretHideList::Hide(const std::string& profile,
                          const std::string& site,
                          std::string& text,
                          bool is_field) const {
  const auto found = lists_.find({profile, site});
  if (found == lists_.end() || text.empty()) {
    return;
  }
  if (found->second.full) {
    text = kHidden;
    return;
  }
  std::vector<Reading> readings = {AsItIs(text)};
  if (text.find_first_of("%+") != std::string::npos) {
    readings.push_back(Decoded(text, /*plus_is_space=*/true));
    readings.push_back(Decoded(text, /*plus_is_space=*/false));
  }
  // All found first and replaced together: a value that is the start of
  // another must not leave the rest of the longer one behind.
  std::vector<std::pair<size_t, size_t>> ranges;
  for (const std::string& value : found->second.values) {
    for (const Reading& reading : readings) {
      if (is_field && reading.text == value) {
        text = kHidden;
        return;
      }
      if (value.size() >= kWordLength) {
        Find(reading, value, /*word=*/value.size() < kAnywhereLength, ranges);
      }
    }
  }
  if (ranges.empty()) {
    return;
  }
  std::ranges::sort(ranges);
  std::string out;
  size_t copied = 0;
  for (size_t i = 0; i < ranges.size();) {
    const size_t begin = ranges[i].first;
    size_t end = ranges[i].second;
    for (++i; i < ranges.size() && ranges[i].first < end; ++i) {
      end = std::max(end, ranges[i].second);
    }
    out.append(text, copied, begin - copied);
    out.append(kHidden);
    copied = end;
  }
  out.append(text, copied);
  text = std::move(out);
}

void SecretHideList::HideIn(const std::string& profile,
                            const std::string& site,
                            base::DictValue& dict) const {
  for (auto [key, value] : dict) {
    if (value.is_string()) {
      // Ids, roles and the like are ours, not the page's.
      if (key == "title" || key == "url" || key == "name" || key == "value" ||
          key == "actual" || key == "message" || key == "href" ||
          key == "refusedUrl") {
        Hide(profile, site, value.GetString(),
             key == "value" || key == "actual");
      }
    } else {
      HideIn(profile, site, value);
    }
  }
}

void SecretHideList::HideIn(const std::string& profile,
                            const std::string& site,
                            base::Value& value) const {
  if (value.is_dict()) {
    HideIn(profile, site, value.GetDict());
  } else if (value.is_list()) {
    for (base::Value& item : value.GetList()) {
      HideIn(profile, site, item);
    }
  }
}

}  // namespace cloud_chrome::local_agent
