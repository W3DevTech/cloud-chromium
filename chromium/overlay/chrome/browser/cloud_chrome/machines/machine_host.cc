// Copyright 2026 The Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#include "chrome/browser/cloud_chrome/machines/machine_host.h"

#include <unistd.h>

#include <algorithm>
#include <array>
#include <string_view>
#include <utility>

#include "base/base_paths.h"
#include "base/files/file_util.h"
#include "base/files/scoped_file.h"
#include "base/functional/bind.h"
#include "base/functional/callback.h"
#include "base/json/json_reader.h"
#include "base/memory/ref_counted.h"
#include "base/no_destructor.h"
#include "base/path_service.h"
#include "base/posix/eintr_wrapper.h"
#include "base/process/launch.h"
#include "base/process/process.h"
#include "base/strings/string_number_conversions.h"
#include "base/strings/string_split.h"
#include "base/strings/string_util.h"
#include "base/synchronization/lock.h"
#include "base/task/bind_post_task.h"
#include "base/task/thread_pool.h"
#include "base/thread_annotations.h"
#include "base/values.h"
#include "chrome/browser/cloud_chrome/machines/machine_wire.h"

namespace cloud_chrome::machines {
namespace {

constexpr char kProgramName[] = "cloudchromium";
// More than any command says.
constexpr size_t kMaxOutput = 64 * 1024;

struct Program {
  base::FilePath path;
  std::optional<base::EnvironmentMap> environment;
};

std::optional<Program>& ProgramForTesting() {
  static base::NoDestructor<std::optional<Program>> program;
  return *program;
}

Program GetProgram() {
  if (ProgramForTesting()) {
    return *ProgramForTesting();
  }
  Program program;
  base::FilePath directory;
  if (base::PathService::Get(base::DIR_EXE, &directory)) {
    program.path = directory.AppendASCII(kProgramName);
  }
  return program;
}

// The first line of `output` that is a JSON value of `type`.
std::optional<base::Value> JsonLine(const std::string& output,
                                    base::Value::Type type) {
  for (std::string_view line : base::SplitStringPiece(
           output, "\n", base::TRIM_WHITESPACE, base::SPLIT_WANT_NONEMPTY)) {
    std::optional<base::Value> value =
        base::JSONReader::Read(line, base::JSON_PARSE_RFC);
    if (value && value->type() == type) {
      return value;
    }
  }
  return std::nullopt;
}

std::string LastLine(const std::string& output) {
  const std::vector<std::string> lines = base::SplitString(
      output, "\n", base::TRIM_WHITESPACE, base::SPLIT_WANT_NONEMPTY);
  return lines.empty() ? std::string("The program did not say why.")
                       : lines.back();
}

}  // namespace

// One command of the program, run off the UI thread. Destroying it ends the
// program and calls nothing more.
class MachineHost::Run {
 public:
  using LineCallback = base::RepeatingCallback<void(const std::string&)>;
  using DoneCallback = base::OnceCallback<void(int, const std::string&)>;

  Run(const std::vector<std::string>& arguments,
      LineCallback line,
      DoneCallback done)
      : line_(std::move(line)),
        done_(std::move(done)),
        process_(base::MakeRefCounted<Process>()) {
    base::ThreadPool::PostTask(
        FROM_HERE,
        {base::MayBlock(), base::WithBaseSyncPrimitives(),
         base::TaskShutdownBehavior::CONTINUE_ON_SHUTDOWN},
        base::BindOnce(
            &Run::Execute, GetProgram(), arguments, process_,
            base::BindPostTaskToCurrentDefault(base::BindRepeating(
                &Run::OnLine, weak_factory_.GetWeakPtr())),
            base::BindPostTaskToCurrentDefault(base::BindOnce(
                &Run::OnDone, weak_factory_.GetWeakPtr()))));
  }
  Run(const Run&) = delete;
  Run& operator=(const Run&) = delete;
  ~Run() {
    if (!ended_) {
      Kill();
    }
  }

 private:
  // The running program, shared with the thread that waits for it.
  struct Process : public base::RefCountedThreadSafe<Process> {
    base::Lock lock;
    base::Process process GUARDED_BY(lock);
    bool ended GUARDED_BY(lock) = false;

   private:
    friend class base::RefCountedThreadSafe<Process>;
    ~Process() = default;
  };

  void Kill() {
    base::AutoLock lock(process_->lock);
    process_->ended = true;
    if (process_->process.IsValid()) {
      process_->process.Terminate(0, /*wait=*/false);
    }
  }

  static void Execute(Program program,
                      std::vector<std::string> arguments,
                      scoped_refptr<Process> shared,
                      LineCallback line,
                      DoneCallback done) {
    base::ScopedFD read_end;
    base::ScopedFD write_end;
    if (!base::CreatePipe(&read_end, &write_end)) {
      std::move(done).Run(-1, "Could not start the program.");
      return;
    }
    base::CommandLine command_line(program.path);
    for (const std::string& argument : arguments) {
      // Appended as written: `--json` is the program's, not a browser switch.
      command_line.AppendArgNative(argument);
    }
    base::LaunchOptions options;
    options.fds_to_remap = {{write_end.get(), STDOUT_FILENO},
                            {write_end.get(), STDERR_FILENO}};
    // It asks systemd and tries the browser's sandbox, as from a terminal.
    options.allow_new_privs = true;
    base::PathService::Get(base::DIR_HOME, &options.current_directory);
    if (program.environment) {
      options.clear_environment = true;
      options.environment = *program.environment;
    }
    base::Process waiter;
    {
      base::AutoLock lock(shared->lock);
      if (shared->ended) {
        return;
      }
      shared->process = base::LaunchProcess(command_line, options);
      if (shared->process.IsValid()) {
        waiter = shared->process.Duplicate();
      }
    }
    write_end.reset();
    if (!waiter.IsValid()) {
      std::move(done).Run(-1, "Could not start the program.");
      return;
    }
    std::string output;
    std::string pending;
    std::array<char, 4096> buffer;
    while (true) {
      const ssize_t count = HANDLE_EINTR(
          read(read_end.get(), buffer.data(), buffer.size()));
      if (count <= 0) {
        break;
      }
      const std::string_view chunk(buffer.data(), static_cast<size_t>(count));
      if (output.size() < kMaxOutput) {
        output.append(chunk);
      }
      pending.append(chunk);
      for (size_t end = pending.find('\n'); end != std::string::npos;
           end = pending.find('\n')) {
        line.Run(pending.substr(0, end));
        pending.erase(0, end + 1);
      }
      if (pending.size() > kMaxOutput) {
        pending.clear();
      }
    }
    int exit_code = -1;
    if (!waiter.WaitForExit(&exit_code)) {
      exit_code = -1;
    }
    {
      base::AutoLock lock(shared->lock);
      shared->process.Close();
    }
    std::move(done).Run(exit_code, output);
  }

  void OnLine(const std::string& line) {
    if (line_) {
      line_.Run(line);
    }
  }

  void OnDone(int exit_code, const std::string& output) {
    ended_ = true;
    // May delete this.
    std::move(done_).Run(exit_code, output);
  }

  const LineCallback line_;
  DoneCallback done_;
  const scoped_refptr<Process> process_;
  bool ended_ = false;
  base::WeakPtrFactory<Run> weak_factory_{this};
};

MachineHost::State::State() = default;
MachineHost::State::State(const State&) = default;
MachineHost::State& MachineHost::State::operator=(const State&) = default;
MachineHost::State::~State() = default;

MachineHost::MachineHost() = default;
MachineHost::~MachineHost() = default;

// static
void MachineHost::SetProgramForTesting(const base::FilePath& program,
                                       base::EnvironmentMap environment) {
  ProgramForTesting() = Program{program, std::move(environment)};
}

void MachineHost::Refresh() {
  if (refreshing_) {
    refresh_again_ = true;
    return;
  }
  refreshing_ = true;
  base::ThreadPool::PostTaskAndReplyWithResult(
      FROM_HERE, {base::MayBlock()},
      base::BindOnce(&base::PathExists, GetProgram().path),
      base::BindOnce(&MachineHost::OnFound, weak_factory_.GetWeakPtr()));
}

void MachineHost::OnFound(bool has_program) {
  state_.has_program = has_program;
  if (!has_program) {
    state_.known = true;
    refreshing_ = false;
    Changed();
    return;
  }
  status_run_ = std::make_unique<Run>(
      std::vector<std::string>{"status", "--json"}, Run::LineCallback(),
      base::BindOnce(&MachineHost::OnStatus, base::Unretained(this)));
}

void MachineHost::OnStatus(int exit_code, const std::string& output) {
  const std::optional<base::Value> value =
      JsonLine(output, base::Value::Type::DICT);
  status_problems_.clear();
  state_.running = false;
  state_.name.clear();
  state_.address.clear();
  if (!value) {
    status_problems_.push_back(LastLine(output));
  } else {
    const base::DictValue& status = value->GetDict();
    state_.running = status.FindBool("running").value_or(false);
    if (const std::string* name = status.FindString("name")) {
      state_.name = SanitizeMachineName(*name);
    }
    if (const std::string* address = status.FindString("address")) {
      state_.address = *address;
    }
    if (const base::ListValue* checks = status.FindList("checks")) {
      for (const base::Value& check : *checks) {
        const base::DictValue* entry = check.GetIfDict();
        const std::string* text = entry ? entry->FindString("text") : nullptr;
        if (text && !entry->FindBool("ok").value_or(false)) {
          status_problems_.push_back(*text);
        }
      }
    }
  }
  status_run_ = std::make_unique<Run>(
      std::vector<std::string>{"devices", "--json"}, Run::LineCallback(),
      base::BindOnce(&MachineHost::OnBrowsers, base::Unretained(this)));
}

void MachineHost::OnBrowsers(int exit_code, const std::string& output) {
  status_run_.reset();
  if (const std::optional<base::Value> value =
          JsonLine(output, base::Value::Type::LIST)) {
    state_.browsers.clear();
    for (const base::Value& item : value->GetList()) {
      const base::DictValue* entry = item.GetIfDict();
      const std::string* id = entry ? entry->FindString("id") : nullptr;
      if (!id) {
        continue;
      }
      Browser browser;
      browser.id = *id;
      if (const std::string* name = entry->FindString("name")) {
        browser.name = SanitizeMachineName(*name);
      }
      if (const std::string* login = entry->FindString("login")) {
        browser.login = SanitizeMachineName(*login);
      }
      browser.paired_at_ms = entry->FindDouble("pairedAtMs").value_or(0);
      browser.last_used_ms = entry->FindDouble("lastUsedAtMs").value_or(0);
      state_.browsers.push_back(std::move(browser));
    }
  }
  state_.known = true;
  refreshing_ = false;
  if (std::exchange(refresh_again_, false)) {
    Refresh();
  }
  Changed();
}

void MachineHost::TurnOn() {
  if (state_.busy != Busy::kNone || pairing_run_) {
    return;
  }
  state_.busy = Busy::kTurningOn;
  StartPairingRun("setup");
}

void MachineHost::AddBrowser() {
  if (state_.busy != Busy::kNone || pairing_run_) {
    return;
  }
  state_.busy = Busy::kAddingBrowser;
  StartPairingRun("pair");
}

void MachineHost::StartPairingRun(const std::string& command) {
  cancel_code_ = false;
  code_expired_ = false;
  in_problem_ = false;
  action_problems_.clear();
  state_.steps.clear();
  state_.paired.clear();
  state_.code.reset();
  pairing_run_ = std::make_unique<Run>(
      std::vector<std::string>{command},
      base::BindRepeating(&MachineHost::OnPairingLine, base::Unretained(this)),
      base::BindOnce(&MachineHost::OnPairingDone, base::Unretained(this)));
  Changed();
}

void MachineHost::OnPairingLine(const std::string& line) {
  const std::string_view text(line);
  // What `setup` writes: a mark, the words, and indented lines that go with a
  // problem.
  if (in_problem_ && text.starts_with("          ")) {
    base::StrAppend(&action_problems_.back(),
                    {"\n", base::TrimWhitespaceASCII(text, base::TRIM_ALL)});
    Changed();
    return;
  }
  in_problem_ = false;
  if (text.starts_with("  FIX   ")) {
    action_problems_.emplace_back(text.substr(8));
    in_problem_ = true;
  } else if (text.starts_with("  ok    ") || text.starts_with("  ->    ") ||
             text.starts_with("  note  ")) {
    state_.steps.emplace_back(text.substr(8));
  } else if (text.starts_with("Link   ")) {
    // A page that was loaded again shows the code.
    const bool unseen = cancel_code_ && !HasObservers();
    cancel_code_ = false;
    if (unseen) {
      EndCode();
      Refresh();
    } else {
      const std::string link(
          base::TrimWhitespaceASCII(text.substr(7), base::TRIM_ALL));
      Code code;
      code.link = link;
      if (const std::optional<PairingLink> parsed = ParsePairingLink(link)) {
        code.code =
            parsed->code.substr(0, 4) + "-" + parsed->code.substr(4);
        code.address =
            parsed->host + ":" + base::NumberToString(parsed->port);
        code.id_start = parsed->machine_id.substr(0, 8);
      }
      state_.code = std::move(code);
      // The computer is set up; what is left is the wait for a browser.
      state_.busy = Busy::kNone;
      state_.steps.clear();
      Refresh();
    }
  } else if (text.starts_with("Works once. Expires in ") && state_.code) {
    const std::string_view rest = text.substr(23);
    int minutes = 0;
    if (base::StringToInt(rest.substr(0, rest.find(' ')), &minutes) &&
        minutes > 0) {
      state_.code->minutes = minutes;
    }
  } else if (text.starts_with("Paired: ")) {
    state_.paired = SanitizeMachineName(std::string(text.substr(8)));
    state_.code.reset();
    Refresh();
  } else if (text.starts_with("The code expired")) {
    // Its words are for a terminal.
    code_expired_ = true;
    state_.code.reset();
  }
  Changed();
}

void MachineHost::OnPairingDone(int exit_code, const std::string& output) {
  pairing_run_.reset();
  if (code_expired_) {
    action_problems_.push_back(
        "The code expired. Choose Add a browser for a new one.");
  } else if (exit_code != 0 && action_problems_.empty()) {
    action_problems_.push_back(LastLine(output));
  }
  state_.code.reset();
  state_.busy = Busy::kNone;
  Refresh();
  Changed();
}

void MachineHost::EndCode() {
  pairing_run_.reset();
  state_.code.reset();
  state_.busy = Busy::kNone;
  cancel_code_ = false;
}

void MachineHost::CancelCode() {
  if (!pairing_run_) {
    return;
  }
  // `setup` is not cut off halfway: it goes on until its code, which is then
  // withdrawn.
  if (state_.busy == Busy::kTurningOn) {
    cancel_code_ = true;
    return;
  }
  EndCode();
  Refresh();
  Changed();
}

void MachineHost::TurnOff() {
  if (state_.busy != Busy::kNone) {
    return;
  }
  EndCode();
  state_.busy = Busy::kTurningOff;
  action_problems_.clear();
  state_.paired.clear();
  state_.steps.clear();
  Changed();
  // Never `uninstall`, which deletes the installed CloudChromium: this may be
  // that very browser, or run beside it.
  action_run_ = std::make_unique<Run>(
      std::vector<std::string>{"disable"}, Run::LineCallback(),
      base::BindOnce(&MachineHost::OnDone, base::Unretained(this)));
}

void MachineHost::RemoveBrowser(const std::string& id) {
  if (state_.busy == Busy::kTurningOn || state_.busy == Busy::kTurningOff ||
      state_.busy == Busy::kRemoving) {
    return;
  }
  state_.busy = Busy::kRemoving;
  action_problems_.clear();
  state_.paired.clear();
  Changed();
  action_run_ = std::make_unique<Run>(
      std::vector<std::string>{"remove", "--id", id}, Run::LineCallback(),
      base::BindOnce(&MachineHost::OnDone, base::Unretained(this)));
}

void MachineHost::OnDone(int exit_code, const std::string& output) {
  action_run_.reset();
  if (exit_code != 0) {
    action_problems_.push_back(LastLine(output));
  }
  // A code may still be open beside this.
  state_.busy = Busy::kNone;
  Refresh();
  Changed();
}

void MachineHost::Changed() {
  state_.problems.clear();
  // `setup` says some problems twice, the second time at its end.
  for (const std::string& problem :
       !action_problems_.empty() ? action_problems_ : status_problems_) {
    if (!std::ranges::contains(state_.problems, problem)) {
      state_.problems.push_back(problem);
    }
  }
  for (Observer& observer : observers_) {
    observer.OnMachineHostChanged();
  }
}

}  // namespace cloud_chrome::machines
