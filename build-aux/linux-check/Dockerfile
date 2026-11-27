# SPDX-License-Identifier: BSD-2-Clause
# Copyright (c) 2026 Stanislav Sedov <stas@deglitch.com>
#
# The environment of build-aux/linux-check.sh: the packages of the CI Linux
# job (.github/workflows/check.yml), installed with their recommendations as
# the job does (clang's sanitizer runtimes are one), plus what the GitHub
# runner image provides and the tests use as oracles. The build context holds
# this file, the tool builders and the revision's locked specification gems.
#
# BASE selects the distribution; build-aux/linux-check.sh accepts the same
# three. ubuntu:24.04 is the CI job's. ubuntu:22.04 (glibc 2.35) and
# debian:12 (glibc 2.36) check confinement on the glibc releases that
# implement fstat() as newfstatat, which CI's glibc cannot show. Their stock
# kernel headers predate Landlock ABI 3, so cmd/fsimg/sandbox.c would compile
# the Linux backend out and the sandbox tests would skip. Each takes
# linux-libc-dev, and nothing else, from its vendor's newer signed suite:
# Debian's bookworm-backports, and for Ubuntu, which publishes no newer
# headers for 22.04, the release pocket of noble (24.04) on the base's own
# mirror, whose version never changes. Kernel uapi headers are backward
# compatible, so the older glibc builds against them unchanged; apt checks
# the suites' signatures as for any other package. Both distributions ship a
# Ruby older than the 3.2 the tests need, so they build the release the CI
# Ruby floor job builds, verified by its checksum. Debian 12 has no
# hfsprogs, so test/hfsplus-integration.sh skips its fsck.hfsplus and
# mkfs.hfsplus rows there.
ARG BASE=ubuntu:24.04
FROM $BASE
ARG BASE
LABEL fsimg-linux-check=1
ENV DEBIAN_FRONTEND=noninteractive LANG=C.UTF-8
RUN set -eu; \
	case $BASE in \
	ubuntu:24.04) \
		sed -i 's/^Types: deb$/Types: deb deb-src/' \
		    /etc/apt/sources.list.d/ubuntu.sources; \
		headers_suite=; \
		base_packages='ruby ruby-dev ruby-bundler hfsprogs' ;; \
	ubuntu:22.04) \
		sed -i 's/^# deb-src /deb-src /' /etc/apt/sources.list; \
		mirror=$(awk '$1 == "deb" { print $2; exit }' \
		    /etc/apt/sources.list); \
		keyring=/usr/share/keyrings/ubuntu-archive-keyring.gpg; \
		echo "deb [signed-by=$keyring] $mirror noble main" \
		    >/etc/apt/sources.list.d/fsimg-headers.list; \
		headers_suite=noble; \
		base_packages='libssl-dev libyaml-dev hfsprogs' ;; \
	debian:12) \
		sed -i 's/^Types: deb$/Types: deb deb-src/' \
		    /etc/apt/sources.list.d/debian.sources; \
		printf '%s\n' 'Types: deb' 'URIs: http://deb.debian.org/debian' \
		    'Suites: bookworm-backports' 'Components: main' \
		    'Signed-By: /usr/share/keyrings/debian-archive-keyring.gpg' \
		    >/etc/apt/sources.list.d/fsimg-headers.sources; \
		headers_suite=bookworm-backports; \
		base_packages='libssl-dev libyaml-dev' ;; \
	*) \
		echo "unsupported base: $BASE" >&2; \
		exit 1 ;; \
	esac; \
	if test -n "$headers_suite"; then \
		printf '%s\n' 'Package: *' "Pin: release n=$headers_suite" \
		    'Pin-Priority: -1' '' 'Package: linux-libc-dev' \
		    "Pin: release n=$headers_suite" 'Pin-Priority: 990' \
		    >/etc/apt/preferences.d/fsimg-headers; \
	fi; \
	apt-get update; \
	apt-get install -y \
	autoconf automake libtool make pkg-config clang llvm gcc g++ \
	zlib1g-dev liblzma-dev libzstd-dev mtools dosfstools exfatprogs fdisk gdisk zstd pigz \
	python3 git ca-certificates xz-utils file dpkg-dev procps \
	genisoimage xorriso libarchive-tools p7zip-full curl bzip2 sleuthkit \
	liblz4-dev uuid-dev $base_packages; \
	grep -q LANDLOCK_ACCESS_FS_TRUNCATE /usr/include/linux/landlock.h
RUN set -eu; \
	if test "$BASE" != ubuntu:24.04; then \
		source_parent=$(mktemp -d); \
		cd "$source_parent"; \
		curl -fsSLO https://cache.ruby-lang.org/pub/ruby/3.2/ruby-3.2.11.tar.xz; \
		echo 'c13aec0c206725d5d356acbae6e5fd8bffd92dc325aec14fd5dd7795d4b763d2  ruby-3.2.11.tar.xz' | \
		    sha256sum -c -; \
		tar -xf ruby-3.2.11.tar.xz; \
		cd ruby-3.2.11; \
		./configure --prefix=/opt/ruby-3.2 --disable-install-doc >/dev/null; \
		make -j8 >/dev/null; \
		make install >/dev/null; \
		cd /; \
		rm -rf "$source_parent"; \
	fi
ENV PATH=/opt/ruby-3.2/bin:$PATH
COPY build-cdrtools.sh /usr/local/libexec/fsimg/build-cdrtools.sh
RUN sh /usr/local/libexec/fsimg/build-cdrtools.sh /opt/fsimg-cdrtools
ENV PATH=/opt/fsimg-cdrtools/bin:$PATH
COPY build-hfsfuse.sh /usr/local/libexec/fsimg/build-hfsfuse.sh
RUN sh /usr/local/libexec/fsimg/build-hfsfuse.sh /opt/fsimg-hfsfuse
ENV HFSDUMP=/opt/fsimg-hfsfuse/bin/hfsdump
COPY build-msan-zlib.sh /usr/local/libexec/fsimg/build-msan-zlib.sh
RUN source_parent=$(mktemp -d) && cd "$source_parent" && \
	apt-get source zlib && \
	sh /usr/local/libexec/fsimg/build-msan-zlib.sh \
	    "$source_parent"/zlib-*/ /opt/fsimg-msan-zlib && \
	cd / && rm -rf "$source_parent" /var/lib/apt/lists/*
ENV MSAN_ZLIB=/opt/fsimg-msan-zlib
RUN useradd -m fsimg
USER fsimg
WORKDIR /home/fsimg
ENV BUNDLE_PATH=/home/fsimg/gems BUNDLE_FROZEN=true
COPY --chown=fsimg Gemfile Gemfile.lock gems-spec/
RUN bundle install --quiet --gemfile=gems-spec/Gemfile
