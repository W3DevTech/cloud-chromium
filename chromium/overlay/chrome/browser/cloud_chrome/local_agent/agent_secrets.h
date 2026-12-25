// Copyright 2026 The Cloud Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#ifndef CHROME_BROWSER_CLOUD_CHROME_LOCAL_AGENT_AGENT_SECRETS_H_
#define CHROME_BROWSER_CLOUD_CHROME_LOCAL_AGENT_AGENT_SECRETS_H_

#include <map>
#include <set>
#include <string>
#include <string_view>
#include <utility>

#include "base/values.h"
#include "url/gurl.h"

namespace cloud_chrome::local_agent {

// What must not leave for an agent: for each profile and registered site, the
// passwords the person typed. It stays in memory until the browser closes or
// the profile is deleted, so that an agent cannot end its task, come back and
// read the page in clear. Never logged.
class SecretHideList {
 public:
  static constexpr char kHidden[] = "[hidden]";
  // What is kept of one site in one profile. A page can make up passwords, and
  // every value is searched for in every text of a look.
  static constexpr size_t kMaxValues = 200;
  static constexpr size_t kMaxBytes = 32 * 1024;

  SecretHideList();
  SecretHideList(const SecretHideList&) = delete;
  SecretHideList& operator=(const SecretHideList&) = delete;
  ~SecretHideList();

  // The one list of the browser.
  static SecretHideList& Get();

  // The registered domain of `url`, or its host where it has none.
  static std::string SiteOf(const GURL& url);

  // `profile` is empty for the empty profiles, which share one list.
  void Add(const std::string& profile,
           const std::string& site,
           const std::string& value);
  // There were more passwords for the site than are kept. Nothing listed is
  // dropped for a new one; everything from the site is hidden instead.
  void MarkFull(const std::string& profile, const std::string& site);
  bool IsFull(const std::string& profile, const std::string& site) const;
  void Erase(const std::string& profile);

  // Replaces what is listed for the site in `text`, as it stands there or
  // percent-encoded in any way, as in an address. A value of eight or more
  // is replaced anywhere, one of four to seven where it stands as a word of its
  // own, and a shorter one only where a whole field holds it (`is_field`).
  void Hide(const std::string& profile,
            const std::string& site,
            std::string& text,
            bool is_field) const;

  // Hide() over every text of an answer that comes from a page.
  void HideIn(const std::string& profile,
              const std::string& site,
              base::Value& value) const;
  void HideIn(const std::string& profile,
              const std::string& site,
              base::DictValue& dict) const;

 private:
  struct List {
    std::set<std::string> values;
    size_t bytes = 0;
    bool full = false;
  };
  std::map<std::pair<std::string, std::string>, List> lists_;
};

}  // namespace cloud_chrome::local_agent

#endif  // CHROME_BROWSER_CLOUD_CHROME_LOCAL_AGENT_AGENT_SECRETS_H_
