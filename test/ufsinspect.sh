#!/bin/sh
# SPDX-License-Identifier: BSD-2-Clause
# Copyright (c) 2026 Stanislav Sedov <stas@deglitch.com>
set -eu
if ! command -v ruby >/dev/null 2>&1; then
    echo 'SKIP: Ruby is required for the UFS development tool tests'
    exit 77
fi
ruby "$(dirname "$0")/ufsinspect-test.rb"
ruby "$(dirname "$0")/ufscapture-test.rb"
exec ruby "$(dirname "$0")/ufsqualify-test.rb"
