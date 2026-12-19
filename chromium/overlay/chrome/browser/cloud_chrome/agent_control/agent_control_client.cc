// Copyright 2026 The Cloud Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "chrome/browser/cloud_chrome/agent_control/agent_control_client.h"

#include <algorithm>
#include <utility>

#include "base/functional/bind.h"
#include "base/json/json_reader.h"
#include "base/json/json_writer.h"
#include "base/uuid.h"
#include "base/values.h"
#include "net/base/load_flags.h"
#include "net/http/http_request_headers.h"
#include "net/http/http_response_headers.h"
#include "net/traffic_annotation/network_traffic_annotation.h"
#include "services/network/public/cpp/resource_request.h"
#include "services/network/public/cpp/shared_url_loader_factory.h"
#include "services/network/public/cpp/simple_url_loader.h"
#include "services/network/public/mojom/fetch_api.mojom.h"
#include "services/network/public/mojom/url_response_head.mojom.h"

namespace cloud_chrome::agent_control {

namespace {

constexpr size_t kMaxBodyBytes = 256 * 1024;
constexpr base::TimeDelta kShortTimeout = base::Seconds(10);
constexpr base::TimeDelta kPollTimeout = base::Seconds(35);

constexpr net::NetworkTrafficAnnotationTag kAnnotation =
    net::DefineNetworkTrafficAnnotation("cloud_chrome_agent_control", R"(
      semantics {
        sender: "Cloud Chromium agent control view"
        description:
          "Shows the person which agent works in a Space and lets them take "
          "over, hand back or stop it: reads the Space's control view, reports "
          "whether this window is visible, and sends the person's takeover, "
          "hand back or stop request."
        trigger:
          "A Space window that an agent controls is open and the person is "
          "signed in to Cloud Chromium."
        data:
          "The product session, the Space id, whether this window is visible "
          "and uncovered, the reduced-motion setting, and the id of the agent "
          "action whose cursor was shown. No page content."
        destination: OTHER
        destination_other:
          "The product control-plane origin configured by the browser operator."
      }
      policy {
        cookies_allowed: NO
        setting: "Sign out of Cloud Chromium or close the Space window."
        policy_exception_justification:
          "Access requires explicit product configuration and user sign-in."
      })");

std::u16string ErrorFor(RequestKind kind, int status) {
  const char16_t* what = kind == RequestKind::kTakeover   ? u"take over"
                         : kind == RequestKind::kHandBack ? u"hand back"
                                                          : u"stop the agent";
  std::u16string text = u"Could not ";
  text += what;
  if (status == 401 || status == 403) {
    text += u": you are not allowed to control this Space";
  } else if (status == 0) {
    text += u": the control plane did not answer";
  } else if (status == 409) {
    text += u": control changed, try again";
  } else {
    text += u": the control plane refused the request";
  }
  return text;
}

}  // namespace

AgentControlClient::Config::Config() = default;
AgentControlClient::Config::Config(const Config&) = default;
AgentControlClient::Config& AgentControlClient::Config::operator=(
    const Config&) = default;
AgentControlClient::Config::~Config() = default;

AgentControlClient::Report::Report() = default;
AgentControlClient::Report::Report(const Report&) = default;
AgentControlClient::Report& AgentControlClient::Report::operator=(
    const Report&) = default;
AgentControlClient::Report::~Report() = default;

AgentControlClient::AgentControlClient(
    Config config,
    scoped_refptr<network::SharedURLLoaderFactory> factory,
    AgentControlClientObserver* observer)
    : config_(std::move(config)),
      factory_(std::move(factory)),
      observer_(observer) {}

AgentControlClient::~AgentControlClient() = default;

// static
int AgentControlClient::StatusOf(const network::SimpleURLLoader& loader) {
  const auto* info = loader.ResponseInfo();
  return info && info->headers ? info->headers->response_code() : 0;
}

std::unique_ptr<network::SimpleURLLoader> AgentControlClient::MakeLoader(
    const std::string& path,
    const std::string& body_json,
    base::TimeDelta timeout) {
  auto request = std::make_unique<network::ResourceRequest>();
  request->url = config_.origin.Resolve(path);
  request->method = "POST";
  request->credentials_mode = network::mojom::CredentialsMode::kOmit;
  request->redirect_mode = network::mojom::RedirectMode::kError;
  request->load_flags = net::LOAD_DISABLE_CACHE;
  request->headers.SetHeader("Authorization", "Bearer " + config_.bearer);
  auto loader = network::SimpleURLLoader::Create(std::move(request),
                                                 kAnnotation);
  loader->SetAllowHttpErrorResults(true);
  loader->SetTimeoutDuration(timeout);
  loader->AttachStringForUpload(body_json, "application/json");
  return loader;
}

// static
std::optional<ControlView> AgentControlClient::ViewFromBody(
    const std::string& body) {
  const auto parsed = base::JSONReader::ReadDict(body, base::JSON_PARSE_RFC);
  if (!parsed) {
    return std::nullopt;
  }
  const base::DictValue* view = parsed->FindDict("controlView");
  return view ? ParseControlView(*view) : std::nullopt;
}

void AgentControlClient::Deliver(const std::string& body, ViewSource source) {
  std::optional<ControlView> view = ViewFromBody(body);
  if (!view || view->space_id != config_.space_id) {
    return;
  }
  lease_epoch_ = view->lease_epoch;
  runtime_generation_ = view->runtime_generation;
  observer_->OnControlView(std::move(*view), source);
}

void AgentControlClient::Start() {
  if (started_) {
    return;
  }
  started_ = true;
  Poll();
}

void AgentControlClient::Poll() {
  if (connection_lost_ || poll_loader_) {
    return;
  }
  base::DictValue body;
  body.Set("spaceId", config_.space_id);
  if (since_sequence_) {
    body.Set("sinceSequence", static_cast<double>(*since_sequence_));
    body.Set("waitMs", static_cast<int>(kLongPollWait.InMilliseconds()));
  }
  std::string json;
  base::JSONWriter::Write(body, &json);
  poll_loader_ = MakeLoader("/product/control/view", json, kPollTimeout);
  poll_loader_->DownloadToString(
      factory_.get(),
      base::BindOnce(&AgentControlClient::OnPollDone,
                     weak_factory_.GetWeakPtr()),
      kMaxBodyBytes);
}

void AgentControlClient::OnPollDone(std::optional<std::string> body) {
  const int status = StatusOf(*poll_loader_);
  poll_loader_.reset();
  if (status == 401 || status == 403 || status == 404) {
    // Not allowed or no such Space: retrying cannot help.
    connection_lost_ = true;
    observer_->OnConnectionLost();
    return;
  }
  if (!body || status != 200) {
    // A failed or timed out poll: wait a little (longer after repeated
    // failures) and ask again. The view on screen stays as it was.
    poll_failures_ = std::min(poll_failures_ + 1, 5);
    poll_retry_timer_.Start(
        FROM_HERE, base::Seconds(poll_failures_),
        base::BindOnce(&AgentControlClient::Poll, base::Unretained(this)));
    return;
  }
  poll_failures_ = 0;
  const auto view = ViewFromBody(*body);
  if (view && view->space_id == config_.space_id) {
    since_sequence_ = view->sequence;
  }
  // The next poll is scheduled first: the observer may drop this client while
  // it handles the view. A poll that came back at once (nothing to wait for,
  // or no usable view) must not turn into a busy loop.
  poll_retry_timer_.Start(
      FROM_HERE, view ? base::TimeDelta() : base::Seconds(1),
      base::BindOnce(&AgentControlClient::Poll, base::Unretained(this)));
  Deliver(*body, ViewSource::kPoll);
}

void AgentControlClient::ReportWindow(bool watching, bool reduced_motion) {
  Report& report = pending_report_.emplace(pending_report_.value_or(Report()));
  report.watching = watching;
  report.reduced_motion = reduced_motion;
  SendReport();
}

void AgentControlClient::ReportPresented(const std::string& action_id) {
  Report& report = pending_report_.emplace(pending_report_.value_or(Report()));
  report.presented_action_id = action_id;
  SendReport();
}

void AgentControlClient::SendReport() {
  if (report_loader_ || !pending_report_ || connection_lost_) {
    return;
  }
  const Report report = *std::exchange(pending_report_, std::nullopt);
  base::DictValue body;
  body.Set("spaceId", config_.space_id);
  if (report.watching) {
    body.Set("watching", *report.watching);
  }
  if (report.reduced_motion) {
    body.Set("reducedMotion", *report.reduced_motion);
  }
  if (!report.presented_action_id.empty()) {
    body.Set("presentedActionId", report.presented_action_id);
  }
  if (!config_.viewer_id.empty()) {
    body.Set("viewerId", config_.viewer_id);
  }
  std::string json;
  base::JSONWriter::Write(body, &json);
  report_loader_ = MakeLoader("/product/control/view", json, kShortTimeout);
  report_loader_->DownloadToString(
      factory_.get(),
      base::BindOnce(&AgentControlClient::OnReportDone,
                     weak_factory_.GetWeakPtr()),
      kMaxBodyBytes);
}

void AgentControlClient::OnReportDone(std::optional<std::string> body) {
  const int status = StatusOf(*report_loader_);
  report_loader_.reset();
  const auto weak = weak_factory_.GetWeakPtr();
  if (body && status == 200) {
    Deliver(*body, ViewSource::kRequest);
  }
  // Reports that came while this one was running go out now.
  if (weak) {
    SendReport();
  }
}

void AgentControlClient::RequestTakeover() {
  Control(RequestKind::kTakeover);
}
void AgentControlClient::RequestHandBack() {
  Control(RequestKind::kHandBack);
}
void AgentControlClient::RequestStop() {
  Control(RequestKind::kStop);
}

void AgentControlClient::Control(RequestKind kind) {
  if (control_kind_) {
    // One request at a time; a Stop outranks what was running.
    if (kind == RequestKind::kStop || !queued_control_) {
      queued_control_ = kind;
    }
    return;
  }
  control_kind_ = kind;
  control_transition_id_ = base::Uuid::GenerateRandomV4().AsLowercaseString();
  control_attempts_ = 0;
  SendControl();
}

void AgentControlClient::SendControl() {
  if (!control_kind_) {
    return;
  }
  base::DictValue body;
  body.Set("spaceId", config_.space_id);
  body.Set("operation", *control_kind_ == RequestKind::kTakeover   ? "takeover"
                        : *control_kind_ == RequestKind::kHandBack ? "handback"
                                                                   : "stop");
  body.Set("expectedEpoch", static_cast<double>(lease_epoch_));
  body.Set("expectedRuntimeGeneration",
           static_cast<double>(runtime_generation_));
  body.Set("transitionId", control_transition_id_);
  std::string json;
  base::JSONWriter::Write(body, &json);
  ++control_attempts_;
  control_loader_ = MakeLoader("/product/control", json, kPollTimeout);
  control_loader_->DownloadToString(
      factory_.get(),
      base::BindOnce(&AgentControlClient::OnControlDone,
                     weak_factory_.GetWeakPtr()),
      kMaxBodyBytes);
}

void AgentControlClient::OnControlDone(std::optional<std::string> body) {
  const int status = StatusOf(*control_loader_);
  control_loader_.reset();
  const auto weak = weak_factory_.GetWeakPtr();
  if (body && status == 200) {
    Deliver(*body, ViewSource::kRequest);
    if (weak) {
      FinishControl(std::u16string());
    }
    return;
  }
  if (body && status == 202) {
    // The agent has an action under way; the control plane waits for it. Ask
    // again with the same transition id.
    Deliver(*body, ViewSource::kRequest);
    if (!weak) {
      return;
    }
    if (control_attempts_ < kMaxPendingRetries) {
      control_retry_timer_.Start(
          FROM_HERE, kRetryPending,
          base::BindOnce(&AgentControlClient::SendControl,
                         base::Unretained(this)));
      return;
    }
    FinishControl(u"The agent's action is taking too long to finish");
    return;
  }
  FinishControl(ErrorFor(*control_kind_, status));
}

void AgentControlClient::FinishControl(const std::u16string& error) {
  const RequestKind kind = *control_kind_;
  control_kind_.reset();
  const auto weak = weak_factory_.GetWeakPtr();
  observer_->OnRequestFinished(kind, error);
  if (weak && queued_control_) {
    const RequestKind next = *std::exchange(queued_control_, std::nullopt);
    Control(next);
  }
}

}  // namespace cloud_chrome::agent_control
