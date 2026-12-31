#!/usr/bin/env bash
set -euo pipefail

repo_root="$(cd "$(dirname "$0")/../.." && pwd)"
config="$repo_root/nfpm-katsh.yaml"
if [ ! -f "$config" ]; then
	echo "missing shell package config: $config" >&2
	exit 1
fi

tmp="$(mktemp -d)"
trap 'rm -rf "$tmp"' EXIT

VERSION="${VERSION:-0.0.0}" nfpm pkg --config "$config" --packager deb --target "$tmp/katsh.deb"
dpkg-deb -x "$tmp/katsh.deb" "$tmp/root"
output="$("$tmp/root/usr/bin/katsh" -c 'printf "%s\n" package-ok')"
if [ "$output" != "package-ok" ]; then
	echo "unexpected output from packaged katsh: $output" >&2
	exit 1
fi
