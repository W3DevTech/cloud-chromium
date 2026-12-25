// Copyright 2026 The Cloud Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#ifndef CHROME_BROWSER_CLOUD_CHROME_LOCAL_AGENT_AGENT_SECRETS_H_
#define CHROME_BROWSER_CLOUD_CHROME_LOCAL_AGENT_AGENT_SECRETS_H_

#include <deque>
#include <map>
#include <set>
#include <string>
#include <string_view>
#include <utility>

#include "base/values.h"
#include "url/gurl.h"
#include "url/origin.h"

namespace content {
class WebContents;
}

namespace cloud_chrome::local_agent {

// The browser is about to keep a secret. A crash dump made from now on holds
// the stacks and registers only, not the memory they point at, where the
// secrets are. Dumps are never uploaded in this build, but they stay on disk.
void KeepHeapOutOfCrashDumps();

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
  // The same of a document, by its origin and not its address: an about:blank
  // or blob: page is the site that made it, and reads and writes its fields.
  static std::string SiteOf(const url::Origin& origin);
  // The site of the page a tab shows, under which its passwords are listed.
  static std::string SiteOfPage(content::WebContents* contents);

  // `profile` is empty for the empty profiles, which share one list.
  void Add(const std::string& profile,
           const std::string& site,
           const std::string& value);
  // There were more passwords for the site than are kept. Nothing listed is
  // dropped for a new one; everything from the site is hidden instead.
  void MarkFull(const std::string& profile, const std::string& site);
  bool IsFull(const std::string& profile, const std::string& site) const;
  void Erase(const std::string& profile);

  // Says that an agent acts on the tab, of its Space in `profile`: what the
  // browser records about it is looked through, see KeptOutOfRecords(). Only
  // such tabs are; the person's other tabs are never touched.
  static void MarkTab(content::WebContents* contents,
                      const std::string& profile);
  // Whether the last thing done to the page was an agent's: nothing it left
  // there is offered for saving until the person uses the page themselves.
  static bool IsLeftByAgent(content::WebContents* contents);
  // Whether the address (from its path on) or the title of a marked tab holds
  // a listed value of any site of its profile. Such a page goes into no
  // history, synced tab or saved session: a form sent with GET puts the
  // password into the address.
  bool KeptOutOfRecords(content::WebContents* contents,
                        const GURL& url,
                        const std::u16string& title) const;
  // For saved sessions and recently closed tabs, which know no tab: whether
  // this very address was one of a marked tab that KeptOutOfRecords() refused.
  bool IsKeptOutAddress(const GURL& url) const;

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
  // Whether `text` holds a value listed for some site of `profile`. A full
  // list counts only for `site`.
  bool Holds(const std::string& profile,
             const std::string& site,
             const std::string& text) const;
  std::map<std::pair<std::string, std::string>, List> lists_;
  // Profile and address, the oldest first. Bounded: a page can make them up.
  mutable std::deque<std::pair<std::string, std::string>> kept_out_;
};

}  // namespace cloud_chrome::local_agent

#endif  // CHROME_BROWSER_CLOUD_CHROME_LOCAL_AGENT_AGENT_SECRETS_H_
