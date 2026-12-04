# SPDX-License-Identifier: BSD-2-Clause
# frozen_string_literal: true
# Copyright (c) 2026 Stanislav Sedov <stas@deglitch.com>

require "tmpdir"
require "fsimg_spec/ufs"

class UfsRulesTest < Minitest::Test
  Ufs = FsimgSpec::Ufs

  def test_every_rule_has_valid_and_targeted_witnesses_with_classified_expectations
    with_cases do |cases, registry|
      registry.rules.each do |rule|
        witnesses = rule.domain.call
        assert witnesses.any? { _1.intended.nil? }, rule.id
        assert witnesses.any? { _1.intended == rule.id }, rule.id
        witnesses.each do |witness|
          result = cases.call(witness)
          assert_nil result.defect, "#{witness.id}: #{result.defect}"
          assert_equal "unavailable", result.oracles.call(nil, nil).observations.fetch("fsck_ffs").state
          ids = result.kase.classification.rule_ids
          if witness.intended
            assert_includes ids, rule.id, witness.id
            refute result.kase.expected.values.all?(&:unclassified), witness.id
          else
            assert_empty ids, "#{witness.id}: #{ids}"
          end
        end
      end
    end
  end

  def test_combined_profiles_classify_without_violations
    with_cases do |cases, registry|
      Ufs::Witnesses.deterministic(registry).select { _1.intended.nil? }.each do |witness|
        result = cases.call(witness)
        assert_nil result.defect, witness.id
        assert_empty result.kase.classification.rule_ids, witness.id
      end
    end
  end

  def test_rule_sources_name_design_sections
    source = File.read(File.expand_path("../../../../specs/design-ufs.md", __dir__))
    anchors = source.lines.filter_map { _1[/\A\#{2,3} (.+)/, 1] }.map do |heading|
      heading.downcase.gsub(/[^a-z0-9 -]/, "").tr(" ", "-")
    end
    Ufs::Rules.registry.rules.each { assert_includes anchors, _1.source.split("#").last, _1.id }
  end

  def test_ufs1_stagger_cannot_push_the_inode_table_outside_its_group
    with_cases do |cases, _|
      witness = Ufs::Witnesses.for_rule("ufs.sb.offsets").find { _1.parameters[:version] == 1 }
      model = cases.call(witness).model
      changed = model.with(sb: model.sb.with(ncg: 2, size_fragments: 8192, old_cgoffset: 4090, old_cgmask: -2))
      refute Ufs::Rules.offsets?(changed)
      # A mask can name a stagger bit no actual group index reaches.
      unused_stagger = model.with(sb: model.sb.with(old_cgoffset: 4090, old_cgmask: -2))
      assert Ufs::Rules.offsets?(unused_stagger)
    end
  end

  def test_empty_physical_dot_record_cannot_be_replaced_by_a_later_live_record
    with_cases do |cases, _|
      witness = Ufs::Witnesses.for_rule("ufs.dir.parent").first
      mutations = [Ufs::Witnesses.integer(Ufs::Witnesses.dir(0), 0),
                   Ufs::Witnesses.integer(Ufs::Witnesses.dir(24), 2),
                   Ufs::Witnesses.integer(Ufs::Witnesses.dir(30), 4, width: 1)]
      result = cases.call(witness.with(mutations:))
      refute Ufs::Rules.parent?(result.model.directories.first)
    end
  end

  def test_summary_can_end_at_a_group_boundary_but_must_follow_staggered_metadata
    with_cases do |cases, _|
      witness = Ufs::Witnesses.for_rule("ufs.sb.summary").first
      sb = cases.call(witness).model.sb
      assert Ufs::Rules.summary?(sb.with(csaddr: 4095))
      staggered = sb.with(ncg: 2, size_fragments: 8192, csaddr: 4096 + sb.dblkno,
                          old_cgoffset: 8, old_cgmask: -2)
      refute Ufs::Rules.summary?(staggered, version: 1)
      assert Ufs::Rules.summary?(staggered.with(csaddr: staggered.csaddr + 8), version: 1)
    end
  end

  def test_replay_forced_version_must_match_the_selected_superblock
    with_cases do |cases, _|
      witness = Ufs::Witnesses.for_rule("ufs.identity").find { _1.parameters[:version] == 1 }
      recipe = cases.call(witness).kase.recipe.with(forced_format: "ufs2")
      result = cases.replay(recipe)
      assert_includes result.kase.classification.rule_ids, "ufs.identity.forced"
      assert_equal ["FSIMG_EFORMAT"], result.kase.expected.fetch("info").statuses.map(&:to_s)
    end
  end

  private

  def with_cases
    Dir.mktmpdir("ufs-rules-") do |directory|
      Dir.mkdir(File.join(directory, "trials"), 0o700)
      registry = Ufs::Rules.registry
      cases = Ufs::Cases.new(registry:, cache: FsimgSpec::FixtureCache.new(File.join(directory, "cache")),
                            ceilings: FsimgSpec.fetch_profile("quick").ceilings,
                            name_trials: FsimgSpec::NameTrials.new(File.join(directory, "trials")))
      yield cases, registry
    end
  end
end
