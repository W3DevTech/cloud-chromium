# Local command reference: run `make` or `make help`.
# Every recipe runs in Bash, which sources the repo's .env through BASH_ENV.
# .env is local and ignored by Git; its exported settings reach all child tools.
# Paths in .env keep Chromium tools/caches on /data. CHROMIUM_OUT is relative
# to deps/chromium; change it in .env to select another build directory.
# These commands use the existing Linux bootstrap (deps/src -> chromium).
# Docker is optional. Installing host OS prerequisites still uses /usr.
# `make -C /data/code/cloud-chromium <target>` works from another directory.

SHELL := /bin/bash
.SHELLFLAGS := -eu -o pipefail -c
.ONESHELL:
.DEFAULT_GOAL := help
REPO_ROOT := $(abspath $(dir $(lastword $(MAKEFILE_LIST))))
export BASH_ENV := $(REPO_ROOT)/.env
export REPO_ROOT

ifeq ($(wildcard $(REPO_ROOT)/.env),)
$(error Missing repository .env: restore the local environment file before running commands)
endif

.PHONY: help env install test test-integration check-pin sync hooks gen args build version disk

help: ## Show all supported commands
	@printf 'Usage: make <target>\n\n'
	awk 'BEGIN { FS = ":.*## " } /^[a-zA-Z0-9_-]+:.*## / { printf "  %-18s %s\n", $$1, $$2 }' "$$REPO_ROOT/Makefile"

env: ## Show selected build paths and tool locations (does not dump secrets)
	@printf 'Repository: %s\nBuild output: %s/deps/chromium/%s\n' "$$REPO_ROOT" "$$REPO_ROOT" "$$CHROMIUM_OUT"
	printf 'XDG config: %s\nXDG cache: %s\nCIPD cache: %s\nGit cache: %s\n' "$$XDG_CONFIG_HOME" "$$XDG_CACHE_HOME" "$$CIPD_CACHE_DIR" "$$GIT_CACHE_PATH"
	command -v gclient gn autoninja bun

install: ## Install/link Bun workspace dependencies
	@cd "$$REPO_ROOT"
	bun install

test: ## Run the outer scaffold tests without traversing Chromium
	@cd "$$REPO_ROOT"
	bun test ./packages/contracts/test ./packages/auth/test ./packages/launcher/test ./services/control-plane/test ./tests/integration

test-integration: ## Run only the SDK/control-plane integration tests
	@cd "$$REPO_ROOT"
	bun run test:integration

check-pin: ## Verify Chromium HEAD matches the outer repository's indexed gitlink
	@cd "$$REPO_ROOT"
	pin=$$(git ls-files --stage -- deps/chromium | awk '$$1 == "160000" && $$3 == "0" { print $$2 }')
	actual=$$(git -C deps/chromium rev-parse HEAD)
	if [[ -z "$$pin" || "$$actual" != "$$pin" ]]; then
	  printf 'Chromium pin mismatch: index=%s checkout=%s\n' "$$pin" "$$actual" >&2
	  exit 1
	fi
	printf 'Chromium pin: %s\n' "$$actual"

sync: check-pin ## Sync DEPS at the existing pin without hooks; then run make hooks
	@cd "$$REPO_ROOT/deps"
	pin=$$(git -C chromium rev-parse HEAD)
	gclient sync --nohooks --jobs 16 --revision "chromium@$$pin"
	test "$$(git -C chromium rev-parse HEAD)" = "$$pin"

hooks: ## Download/configure the pinned Chromium toolchain and generated inputs
	@cd "$$REPO_ROOT/deps"
	gclient runhooks

gen: ## Generate build files with the product GN arguments (infra/ci/gn-args/linux.gn); FORCE=1 replaces other arguments
	@cd "$$REPO_ROOT/deps/chromium"
	# The same arguments file as the CI build. Without sccache on PATH the compiler wrapper is left out.
	omit=()
	command -v sccache >/dev/null || omit=(--omit cc_wrapper)
	wanted=$$(python3 "$$REPO_ROOT/infra/ci/gn-args.py" linux --lines "$${omit[@]}")
	norm() { sed -e 's/[[:space:]]//g' -e '/^#/d' -e '/^$$/d' | sort; }
	# An existing args.gn that holds only comments means Chromium's defaults (debug, component, DCHECKs on), which differ
	# from the product arguments too; an empty normalised content therefore counts as different.
	if [[ -e "$$CHROMIUM_OUT/args.gn" && "$${FORCE:-0}" != 1 ]] \
	    && [[ "$$(norm < "$$CHROMIUM_OUT/args.gn")" != "$$(norm <<< "$$wanted")" ]]; then
	  printf '%s has other GN arguments than infra/ci/gn-args/linux.gn (or only the default comment, meaning Chromium defaults). Run make gen FORCE=1 to replace them.\n' "$$CHROMIUM_OUT" >&2
	  exit 1
	fi
	mkdir -p "$$CHROMIUM_OUT"
	printf '%s\n' "$$wanted" > "$$CHROMIUM_OUT/args.gn"
	gn gen "$$CHROMIUM_OUT"

args: ## Edit GN build arguments (uses your configured editor)
	@cd "$$REPO_ROOT/deps/chromium"
	gn args "$$CHROMIUM_OUT"

build: ## Build/rebuild Chromium incrementally (run make gen for a new output)
	@cd "$$REPO_ROOT/deps/chromium"
	autoninja -C "$$CHROMIUM_OUT" chrome

version: ## Print the built browser version; does not validate page rendering
	@cd "$$REPO_ROOT/deps/chromium"
	"$$CHROMIUM_OUT/CloudChromium" --version

disk: ## Show remaining space on /data and the system volume
	@df -h /data /
