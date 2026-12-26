// Copyright 2026 The Chromium Authors
// Use of this source code is governed by a BSD-style license that can be
// found in the LICENSE file.

#ifndef CHROME_BROWSER_CLOUD_CHROME_MACHINES_MACHINE_HOST_H_
#define CHROME_BROWSER_CLOUD_CHROME_MACHINES_MACHINE_HOST_H_

#include <memory>
#include <optional>
#include <string>
#include <vector>

#include "base/environment.h"
#include "base/files/file_path.h"
#include "base/memory/scoped_refptr.h"
#include "base/memory/weak_ptr.h"
#include "base/observer_list.h"
#include "base/observer_list_types.h"

namespace cloud_chrome::machines {

// Letting the person's other browsers use this computer (Linux, design 4.7):
// runs the `cloudchromium` program that ships beside the browser, the same
// commands a terminal would, and gives what they said. The pairing link and
// code are kept in memory only while they work, and never logged.
class MachineHost {
 public:
  class Observer : public base::CheckedObserver {
   public:
    virtual void OnMachineHostChanged() = 0;
  };

  // A browser paired with this computer.
  struct Browser {
    std::string id;
    std::string name;
    std::string login;
    double paired_at_ms = 0;
    double last_used_ms = 0;
  };

  // A pairing code that is open now.
  struct Code {
    std::string link;
    std::string code;
    // For a person who types these instead of the link.
    std::string address;
    std::string id_start;
    // How long the code works, as the program says.
    int minutes = 5;
  };

  enum class Busy { kNone, kTurningOn, kTurningOff, kAddingBrowser, kRemoving };

  struct State {
    State();
    State(const State&);
    State& operator=(const State&);
    ~State();

    // False until the program answered once, or was found to be missing.
    bool known = false;
    bool has_program = false;
    // The service runs.
    bool running = false;
    std::string name;
    std::string address;
    Busy busy = Busy::kNone;
    // What `setup` has done so far.
    std::vector<std::string> steps;
    // What to fix, in the program's words.
    std::vector<std::string> problems;
    std::vector<Browser> browsers;
    std::optional<Code> code;
    // The browser that used the last code.
    std::string paired;
  };

  MachineHost();
  MachineHost(const MachineHost&) = delete;
  MachineHost& operator=(const MachineHost&) = delete;
  ~MachineHost();

  const State& state() const { return state_; }
  // Asks the program what runs and who is paired.
  void Refresh();
  // `setup`: keeps the service running after restarts, then shows a code.
  void TurnOn();
  // `disable`: stops and removes the service. No file of CloudChromium goes,
  // and profiles and paired browsers stay.
  void TurnOff();
  // `pair`: a code for one more browser.
  void AddBrowser();
  // Withdraws the open code.
  void CancelCode();
  void RemoveBrowser(const std::string& id);

  void AddObserver(Observer* observer) { observers_.AddObserver(observer); }
  void RemoveObserver(Observer* observer) {
    observers_.RemoveObserver(observer);
  }
  bool HasObservers() const { return !observers_.empty(); }

  // Runs `program` with only `environment` instead of the one beside the
  // browser. For tests only.
  static void SetProgramForTesting(const base::FilePath& program,
                                   base::EnvironmentMap environment);

 private:
  class Run;

  void OnFound(bool has_program);
  void OnStatus(int exit_code, const std::string& output);
  void OnBrowsers(int exit_code, const std::string& output);
  // `setup` or `pair`, which say things while they run.
  void StartPairingRun(const std::string& command);
  void OnPairingLine(const std::string& line);
  void OnPairingDone(int exit_code, const std::string& output);
  void OnDone(int exit_code, const std::string& output);
  void EndCode();
  void Changed();

  State state_;
  // What the last action could not do, and what `status` says is wrong.
  std::vector<std::string> action_problems_;
  std::vector<std::string> status_problems_;
  bool refreshing_ = false;
  bool refresh_again_ = false;
  // A page closed before `setup` showed its code.
  bool cancel_code_ = false;
  bool code_expired_ = false;
  // The last line of `setup` was a problem, so indented lines go with it.
  bool in_problem_ = false;
  std::unique_ptr<Run> status_run_;
  std::unique_ptr<Run> pairing_run_;
  std::unique_ptr<Run> action_run_;
  base::ObserverList<Observer> observers_;
  base::WeakPtrFactory<MachineHost> weak_factory_{this};
};

}  // namespace cloud_chrome::machines

#endif  // CHROME_BROWSER_CLOUD_CHROME_MACHINES_MACHINE_HOST_H_
