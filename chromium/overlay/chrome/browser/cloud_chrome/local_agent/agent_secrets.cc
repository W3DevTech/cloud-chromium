// Copyright 2026 The Cloud Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "chrome/browser/cloud_chrome/local_agent/agent_secrets.h"

#include <algorithm>
#include <numeric>
#include <vector>

#include "base/no_destructor.h"
#include "base/strings/strcat.h"
#include "base/strings/string_util.h"
#include "base/strings/utf_string_conversions.h"
#include "build/build_config.h"
#include "content/public/browser/navigation_handle.h"
#include "content/public/browser/render_frame_host.h"
#include "content/public/browser/web_contents.h"
#include "content/public/browser/web_contents_observer.h"
#include "content/public/browser/web_contents_user_data.h"
#include "net/base/registry_controlled_domains/registry_controlled_domain.h"

#if BUILDFLAG(IS_LINUX) || BUILDFLAG(IS_MAC)
#include "third_party/crashpad/crashpad/client/crashpad_info.h"  // nogncheck
#endif

namespace cloud_chrome::local_agent {

namespace {

constexpr size_t kAnywhereLength = 8;
constexpr size_t kWordLength = 4;
constexpr size_t kMaxKeptOutAddresses = 1000;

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

// Follows a marked tab: its addresses are looked at before anything records
// them, and the person using the page ends what the agent left there.
class TabMark : public content::WebContentsUserData<TabMark>,
                public content::WebContentsObserver {
 public:
  ~TabMark() override = default;

  std::string profile;
  bool left_by_agent = true;

  void DidStartNavigation(content::NavigationHandle* navigation) override {
    Look(navigation);
  }
  void DidRedirectNavigation(content::NavigationHandle* navigation) override {
    Look(navigation);
  }
  void ReadyToCommitNavigation(
      content::NavigationHandle* navigation) override {
    Look(navigation);
  }
  // Only input of the person's comes this way: an agent's is made in the page.
  void DidGetUserInteraction(const blink::WebInputEvent& event) override {
    left_by_agent = false;
  }

 private:
  friend class content::WebContentsUserData<TabMark>;
  explicit TabMark(content::WebContents* web_contents)
      : content::WebContentsUserData<TabMark>(*web_contents),
        content::WebContentsObserver(web_contents) {}

  void Look(content::NavigationHandle* navigation) {
    SecretHideList::Get().KeptOutOfRecords(
        web_contents(), navigation->GetURL(), std::u16string());
  }

  WEB_CONTENTS_USER_DATA_KEY_DECL();
};

WEB_CONTENTS_USER_DATA_KEY_IMPL(TabMark);

// What a password sent with a form can be in: not the scheme and host.
std::string AfterHost(const GURL& url) {
  return base::StrCat(
      {url.password(), " ", url.path(), "?", url.query(), "#", url.ref()});
}

}  // namespace

SecretHideList::SecretHideList() = default;
SecretHideList::~SecretHideList() = default;

void KeepHeapOutOfCrashDumps() {
#if BUILDFLAG(IS_LINUX) || BUILDFLAG(IS_MAC)
  // Crashpad's handler reads this from the process when it writes the dump.
  crashpad::CrashpadInfo::GetCrashpadInfo()
      ->set_gather_indirectly_referenced_memory(crashpad::TriState::kDisabled,
                                                0);
#endif
}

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

// static
std::string SecretHideList::SiteOf(const url::Origin& origin) {
  return SiteOf(origin.GetTupleOrPrecursorTupleIfOpaque().GetURL());
}

// static
std::string SecretHideList::SiteOfPage(content::WebContents* contents) {
  return SiteOf(contents->GetPrimaryMainFrame()->GetLastCommittedOrigin());
}

void SecretHideList::Add(const std::string& profile,
                         const std::string& site,
                         const std::string& value) {
  if (value.empty()) {
    return;
  }
  KeepHeapOutOfCrashDumps();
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
  std::erase_if(kept_out_,
                [&](const auto& entry) { return entry.first == profile; });
}

// static
void SecretHideList::MarkTab(content::WebContents* contents,
                             const std::string& profile) {
  TabMark::CreateForWebContents(contents);
  TabMark* mark = TabMark::FromWebContents(contents);
  mark->profile = profile;
  mark->left_by_agent = true;
}

// static
bool SecretHideList::IsLeftByAgent(content::WebContents* contents) {
  const TabMark* mark =
      contents ? TabMark::FromWebContents(contents) : nullptr;
  return mark && mark->left_by_agent;
}

bool SecretHideList::Holds(const std::string& profile,
                           const std::string& site,
                           const std::string& text) const {
  for (const auto& [key, list] : lists_) {
    if (key.first != profile || (list.full && key.second != site)) {
      continue;
    }
    std::string hidden = text;
    Hide(key.first, key.second, hidden, /*is_field=*/false);
    if (hidden != text) {
      return true;
    }
  }
  return false;
}

bool SecretHideList::KeptOutOfRecords(content::WebContents* contents,
                                      const GURL& url,
                                      const std::u16string& title) const {
  const TabMark* mark =
      contents && !lists_.empty() ? TabMark::FromWebContents(contents) : nullptr;
  if (!mark) {
    return false;
  }
  const std::string site = SiteOf(url);
  if (url.SchemeIsHTTPOrHTTPS() &&
      Holds(mark->profile, site, AfterHost(url))) {
    if (!IsKeptOutAddress(url)) {
      kept_out_.emplace_back(mark->profile, url.spec());
      if (kept_out_.size() > kMaxKeptOutAddresses) {
        kept_out_.pop_front();
      }
    }
    return true;
  }
  return !title.empty() &&
         Holds(mark->profile, site, base::UTF16ToUTF8(title));
}

bool SecretHideList::IsKeptOutAddress(const GURL& url) const {
  return std::ranges::any_of(kept_out_, [&](const auto& entry) {
    return entry.second == url.spec();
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
          key == "refusedUrl" || key == "defaultValue") {
        Hide(profile, site, value.GetString(),
             key == "value" || key == "actual" || key == "defaultValue");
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
