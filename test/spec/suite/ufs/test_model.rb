# SPDX-License-Identifier: BSD-2-Clause
# frozen_string_literal: true
# Copyright (c) 2026 Stanislav Sedov <stas@deglitch.com>

require "tmpdir"
require "fsimg_spec/ufs"

class UfsModelTest < Minitest::Test
  Ufs = FsimgSpec::Ufs
  W = Ufs::Witnesses

  def test_builder_content_and_hard_links_have_independent_known_digests
    [1, 2].each do |version|
      with_image(version:, kinds: 0) do |image|
        model = Ufs::Model.decode(image)
        assert_empty FsimgSpec::KnownTree.differences("model", actual: model.tree,
          expected: FsimgSpec::KnownTree.of(Ufs::Builder.tree(version:, kinds: 0)))
        assert_equal model.tree.find { _1.path == "tail" }.sha256, model.tree.find { _1.path == "hard" }.sha256
        assert model.runs.any?(&:hole)
        assert model.runs.any? { _1.fragments == 8 && _1.address == 280 }
        assert model.runs.any? { _1.fragments == 2 && _1.address == 272 }
      end
    end
  end

  def test_inline_and_mapped_links_are_decoded_from_their_storage_forms
    [1, 2].each do |version|
      with_image(version:) do |image|
        model = Ufs::Model.decode(image)
        assert_equal "tail".b, model.inodes.fetch(7).target
        assert_equal "x".b * 120, model.inodes.fetch(8).target
      end
    end
  end

  def test_prefixes_and_invalid_size_fields_do_not_raise
    with_image do |image|
      [0, 1, 1375, 8192, 65_536, 66_911].each do |length|
        assert_equal :absent, Ufs::Model.decode(image.truncate(length)).identity
      end
      [0, 1, 4095, 65_537, 0xFFFFFFFF].each do |size|
        changed = W.set_sb(version: 2, offset: 48, value: size).apply(image)
        model = Ufs::Model.decode(changed)
        assert_equal :read, model.identity
        refute Ufs::Rules.sizes?(model.sb)
      end
    end
  end

  def test_truncated_content_records_a_read_violation_in_the_files_scope
    with_image(kinds: 0) do |image|
      model = Ufs::Model.decode(image.truncate(Ufs::Builder::INDIRECT_DATA))
      assert_includes model.missing, "files"
      refute_includes model.unclassified_scopes, "files"
      refute_includes model.unclassified_scopes, "open"
      refute FsimgSpec.undefined?(model.tree)
      assert_includes model.tree.map(&:path), "indirect"
    end
  end

  def test_truncated_inode_records_a_read_violation_in_the_open_scope
    with_image do |image|
      length = Ufs::Builder.inode_offset(2, Ufs::Builder::ROOT) + 1
      model = Ufs::Model.decode(image.truncate(length))
      assert_includes model.missing, "open"
      refute_includes model.unclassified_scopes, "open"
    end
  end

  def test_metadata_budget_stops_directory_decoding
    with_image do |image|
      ceilings = FsimgSpec.fetch_profile("quick").ceilings.with(memory: 1024)
      model = Ufs::Model.decode(image, ceilings:)
      assert_includes model.unclassified_scopes, "directories"
      assert FsimgSpec.undefined?(model.tree)
    end
  end

  def test_cumulative_metadata_budget_bounds_a_chain_of_long_paths
    with_image(hashes: 0) do |image|
      chain = [2, *(12...42)]
      mutations = chain.each_with_index.flat_map do |number, index|
        parent = index.zero? ? 2 : chain[index - 1]
        child = chain[index + 1]
        entries = [[".", number, 4], ["..", parent, 4], * (child ? [["x" * 200, child, 4]] : [])]
        fragment = 512 + index
        raw = Ufs::Layout::Dinode2.new(mode: 0o040755, nlink: 2, size_bytes: 512,
                                      pointers: [fragment].pack("q<")).to_binary_s
        [W.bytes(Ufs::Builder.inode_offset(2, number), raw),
         W.bytes(fragment * 512, Ufs::Builder.directory(entries))]
      end
      changed = mutations.reduce(image) { |view, mutation| mutation.apply(view) }
      ceilings = FsimgSpec.fetch_profile("quick").ceilings.with(depth: 100, path: 65_536)
      complete = Ufs::Model.decode(changed, ceilings:)
      assert_equal 30, complete.tree.size

      bounded = Ufs::Model.decode(changed, ceilings: ceilings.with(memory: 512 << 10))
      assert_includes bounded.unclassified_scopes, "directories"
      assert FsimgSpec.undefined?(bounded.tree)
      assert_operator bounded.paths.size, :<, complete.paths.size
      assert_operator bounded.paths.keys.sum(&:bytesize), :<, 128 << 10
    end
  end

  def test_nonportable_names_are_valid_but_omitted_from_listing
    with_image(hashes: 0) do |image|
      model = Ufs::Model.decode(W.integer(W.dir(32), 255, width: 1).apply(image))
      assert Ufs::Rules.name?(model.directories.first.entries[2])
      refute model.tree.any? { _1.path.include?("\xFF".b) }
      assert model.omitted_names.any?
    end
  end

  def test_ufs1_never_loads_a_group_header
    with_image(version: 1) do |image|
      model = Ufs::Model.decode(W.integer(W.cg(1, 4), 0).apply(image))
      assert_empty model.groups
      refute FsimgSpec.undefined?(model.tree)
    end
  end

  def test_snapshot_content_is_never_mapped
    with_image(hashes: 0) do |image|
      mutations = [W.set_ino(version: 2, number: 3, offset: 88, value: Ufs::SNAPSHOT_FLAG),
                   W.set_ino(version: 2, number: 3, offset: 112, value: -1, width: 8)]
      model = Ufs::Model.decode(mutations.reduce(image) { |view, mutation| mutation.apply(view) })
      refute model.runs.any? { _1.address.negative? }
      assert_includes model.tree.map(&:path), "tail"
    end
  end

  def test_snapshot_flag_on_root_does_not_enter_the_directory_mapper
    with_image(hashes: 0) do |image|
      mutations = [W.set_ino(version: 2, number: 2, offset: 88, value: Ufs::SNAPSHOT_FLAG),
                   W.set_ino(version: 2, number: 2, offset: 112, value: -1, width: 8)]
      model = Ufs::Model.decode(mutations.reduce(image) { |view, mutation| mutation.apply(view) })
      assert_empty model.runs
      assert_empty model.directories
    end
  end

  def test_directory_cycles_terminate_and_violate_the_parent_rule
    with_image do |image|
      # The root's tail record names the root and declares its actual type.
      mutated = [W.integer(W.dir(24), 2), W.integer(W.dir(30), 4, width: 1)]
        .reduce(image) { |view, mutation| mutation.apply(view) }
      model = Ufs::Model.decode(mutated)
      assert model.directories.size <= 3
      refute Ufs::Rules.parent?(model.directories.first)
    end
  end

  def test_path_bound_stops_the_walk_before_retaining_large_paths
    with_image do |image|
      ceilings = FsimgSpec.fetch_profile("quick").ceilings.with(path: 3)
      model = Ufs::Model.decode(image, ceilings:)
      assert_includes model.unclassified_scopes, "directories"
      assert FsimgSpec.undefined?(model.tree)
      assert model.paths.keys.all? { _1.bytesize <= 4 }
    end
  end

  def test_uninitialized_inode_bytes_are_never_decoded
    with_image do |image|
      model = Ufs::Model.decode(W.integer(W.cg(2, 120), 3).apply(image))
      assert_equal [2], model.inodes.keys
    end
  end

  private

  def with_image(**parameters)
    Dir.mktmpdir("ufs-model-") do |directory|
      path = File.join(directory, "image")
      Ufs::Builder.write(path, parameters:, tree: Ufs::Builder.tree(parameters), max_bytes: 4 << 20)
      yield FsimgSpec::ImageView.open(path)
    end
  end
end
