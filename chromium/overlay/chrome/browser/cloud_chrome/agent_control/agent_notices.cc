// Copyright 2026 The Cloud Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "chrome/browser/cloud_chrome/agent_control/agent_notices.h"

#include <algorithm>

#include "base/functional/bind.h"

namespace cloud_chrome::agent_control {

PersonNeed::PersonNeed() = default;
PersonNeed::PersonNeed(const PersonNeed&) = default;
PersonNeed& PersonNeed::operator=(const PersonNeed&) = default;
PersonNeed::~PersonNeed() = default;

AgentNotices::AgentNotices(ShownSpace shown_space)
    : shown_space_(std::move(shown_space)) {}

AgentNotices::~AgentNotices() = default;

void AgentNotices::AgentStarted(StartedSpace space) {
  const auto [window, shown] = shown_space_.Run();
  // Not said to a person who is in that Space, nor saved for when they can be.
  if (!window || shown == space.space_id) {
    return;
  }
  const base::TimeTicks now = base::TimeTicks::Now();
  const auto last = last_start_notice_.find(space.space_id);
  if (last != last_start_notice_.end() && now - last->second < kNoRepeat) {
    return;
  }
  last_start_notice_[space.space_id] = now;
  gathering_.push_back(std::move(space));
  if (!gather_timer_.IsRunning()) {
    gather_timer_.Start(
        FROM_HERE, kGather,
        base::BindOnce(&AgentNotices::PublishStarts, base::Unretained(this)));
  }
}

void AgentNotices::PublishStarts() {
  if (gathering_.empty()) {
    return;
  }
  // A new line replaces the one showing and starts its time again.
  line_ = std::move(gathering_);
  gathering_.clear();
  ++line_serial_;
  line_announced_ = false;
  expiry_timer_.Start(
      FROM_HERE, kStartShown,
      base::BindOnce(&AgentNotices::ExpireStarts, base::Unretained(this)));
  Notify();
}

void AgentNotices::ExpireStarts() {
  line_.clear();
  Notify();
}

void AgentNotices::DropStartLine() {
  gather_timer_.Stop();
  expiry_timer_.Stop();
  gathering_.clear();
  line_.clear();
}

void AgentNotices::SetNeedsPerson(PersonNeed need) {
  const std::string space_id = need.space_id;
  auto matches = [&](const StartedSpace& space) {
    return space.space_id == space_id;
  };
  std::erase_if(gathering_, matches);
  std::erase_if(line_, matches);
  need.order = ++next_order_;
  need.announced = false;
  const base::TimeTicks now = base::TimeTicks::Now();
  const auto last = last_card_.find(space_id);
  need.seen = shown_space_.Run().second == space_id ||
              (last != last_card_.end() && now - last->second < kNoRepeat);
  needs_[space_id] = std::move(need);
  Notify();
}

void AgentNotices::ClearNeedsPerson(const std::string& space_id,
                                    bool handed_back) {
  if (handed_back) {
    last_card_.erase(space_id);
  }
  if (needs_.erase(space_id)) {
    Notify();
  }
}

void AgentNotices::SpaceClosed(const std::string& space_id) {
  auto matches = [&](const StartedSpace& space) {
    return space.space_id == space_id;
  };
  std::erase_if(gathering_, matches);
  std::erase_if(line_, matches);
  needs_.erase(space_id);
  last_card_.erase(space_id);
  last_start_notice_.erase(space_id);
  Notify();
}

void AgentNotices::MarkSeen(const std::string& space_id) {
  const auto it = needs_.find(space_id);
  if (it != needs_.end() && !it->second.seen) {
    it->second.seen = true;
    Notify();
  }
}

void AgentNotices::OnShownSpaceChanged() {
  const std::string shown = shown_space_.Run().second;
  if (const auto it = needs_.find(shown); it != needs_.end()) {
    it->second.seen = true;
  }
  auto matches = [&](const StartedSpace& space) {
    return space.space_id == shown;
  };
  std::erase_if(gathering_, matches);
  std::erase_if(line_, matches);
  Notify();
}

void AgentNotices::Refresh() {
  Notify();
}

std::vector<PersonNeed> AgentNotices::NeedsFor(BrowserWindowInterface* window,
                                               bool unseen_only) const {
  std::vector<PersonNeed> needs;
  const auto [visible, shown] = shown_space_.Run();
  if (!window || window != visible) {
    return needs;
  }
  for (const auto& [space_id, need] : needs_) {
    if (space_id != shown && !(unseen_only && need.seen)) {
      needs.push_back(need);
    }
  }
  std::ranges::sort(needs, std::ranges::greater(), &PersonNeed::order);
  return needs;
}

std::vector<PersonNeed> AgentNotices::Cards(
    BrowserWindowInterface* window) const {
  return NeedsFor(window, /*unseen_only=*/true);
}

std::vector<PersonNeed> AgentNotices::Dots(
    BrowserWindowInterface* window) const {
  return NeedsFor(window, /*unseen_only=*/false);
}

std::vector<StartedSpace> AgentNotices::StartLine(
    BrowserWindowInterface* window) const {
  if (!window || window != shown_space_.Run().first) {
    return {};
  }
  return line_;
}

bool AgentNotices::TakeAnnouncement(const std::string& space_id) {
  const auto it = needs_.find(space_id);
  if (it == needs_.end() || it->second.announced) {
    return false;
  }
  it->second.announced = true;
  // A card is on screen now. One that was held back and never shown does not
  // count against the next.
  if (!it->second.seen) {
    last_card_[space_id] = base::TimeTicks::Now();
  }
  return true;
}

bool AgentNotices::TakeStartAnnouncement() {
  if (line_.empty() || line_announced_) {
    return false;
  }
  line_announced_ = true;
  return true;
}

base::CallbackListSubscription AgentNotices::RegisterOnChanged(
    base::RepeatingClosure callback) {
  return changed_.Add(std::move(callback));
}

void AgentNotices::Notify() {
  changed_.Notify();
}

}  // namespace cloud_chrome::agent_control
