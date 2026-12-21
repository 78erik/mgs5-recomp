#!/bin/bash
set -euo pipefail
cat > /proj/generated/default/codegen.d <<'EOF'
/proj/generated/default/codegen.build.stamp: /proj/mgs5_manifest.toml /proj/src/main.cpp /proj/src/mgs5_hooks.cpp
EOF
find /proj/generated/default -type f -exec touch {} +
touch /proj/generated/default/codegen.build.stamp /proj/generated/default/sources.cmake
echo "codegen.d:"; cat /proj/generated/default/codegen.d
ls -l --time-style=+%s /proj/generated/default/codegen.build.stamp /proj/mgs5_manifest.toml
