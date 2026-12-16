#!/usr/bin/env bash
# Installs CI dependencies from the hosted Ubuntu runner's distro repositories only.
# SPDX-License-Identifier: Apache-2.0
set -euo pipefail

# Unrelated preconfigured vendor feeds must not gate Ubuntu package installs.
ubuntu_sources=(-o Dir::Etc::sourcelist=/etc/apt/sources.list.d/ubuntu.sources -o Dir::Etc::sourceparts=-)
sudo apt-get "${ubuntu_sources[@]}" update
sudo apt-get "${ubuntu_sources[@]}" install --yes "$@"
