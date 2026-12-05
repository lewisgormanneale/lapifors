#!/bin/sh
# Point git at the repository's hooks (run once per clone).
set -e
cd "$(git rev-parse --show-toplevel)"
git config core.hooksPath tools/hooks
echo "Lapifors hooks enabled (core.hooksPath=tools/hooks)."
