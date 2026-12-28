#!/bin/bash
set -e
mkdir -p /etc/apt/keyrings
curl -fsSL https://zoronewbie00.github.io/katzi/KEY.gpg | gpg --dearmor --yes -o /etc/apt/keyrings/slim.gpg
echo "deb [signed-by=/etc/apt/keyrings/slim.gpg] https://zoronewbie00.github.io/katzi ./" > /etc/apt/sources.list.d/slim.list
apt update && apt install -y slim-editor katsh
