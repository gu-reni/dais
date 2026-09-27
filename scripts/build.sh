#!/bin/bash

set -e

echo "Building gateway server..."

# 进入网关目录
cd "$(dirname "$0")/../gateway"

# 创建构建目录
mkdir -p build
cd build

# 运行 CMake
cmake ..

# 编译
echo "Compiling..."
make -j4

echo "Build completed successfully!"
echo "You can run the gateway with: ./run.sh"
