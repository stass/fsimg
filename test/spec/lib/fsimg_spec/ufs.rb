# SPDX-License-Identifier: BSD-2-Clause
# frozen_string_literal: true
# Copyright (c) 2026 Stanislav Sedov <stas@deglitch.com>

require "fsimg_spec"

module FsimgSpec
  # Independently authored from specs/design-ufs.md and the FreeBSD disk
  # structures. Reading needs no allocation map; the builder nevertheless
  # emits consistent maps so an independent checker can qualify its output.
  module Ufs
  end
end

require_relative "ufs/layout"
require_relative "ufs/builder"
require_relative "ufs/model"
require_relative "ufs/rules"
require_relative "ufs/witnesses"
require_relative "ufs/cases"
require_relative "ufs/suite"
