#!/usr/bin/env bash
# Install this repository's pre-push gate (tools/hooks/pre-push) into this clone's git hooks.
# Git hooks are per clone and not version-controlled, so run this once after each clone.
# Same file in Qlite and jText.
set -eu
ROOT="$(git -C "$(dirname "$0")" rev-parse --show-toplevel)"
HOOKS="$(git -C "$ROOT" rev-parse --path-format=absolute --git-path hooks)"
mkdir -p "$HOOKS"
cp "$ROOT/tools/hooks/pre-push" "$HOOKS/pre-push"
chmod +x "$HOOKS/pre-push"
echo "installed $HOOKS/pre-push"
