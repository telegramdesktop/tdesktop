#!/bin/bash

set -eo pipefail
FullExecPath=$PWD
pushd "$(dirname -- "$0")" > /dev/null
FullScriptPath=`pwd`
popd > /dev/null


cd "$FullScriptPath/../docker/centos_env"
python3 gen_dockerfile.py | DOCKER_BUILDKIT=1 docker build -t tdesktop:centos_env -
cd "$FullExecPath"
