#!/bin/bash
set -euo pipefail
cd /mgs5build
if [ ! -f /work/install/bin/rexglue.real ]; then
  cp /work/install/bin/rexglue /work/install/bin/rexglue.real
fi
cat > /work/install/bin/rexglue <<'EOF'
#!/bin/sh
exit 0
EOF
chmod +x /work/install/bin/rexglue
set +e
ninja -C /mgs5build/build mgs5_codegen > /mgs5build/codegen_stub.log 2>&1
rc=$?
set -e
mv /work/install/bin/rexglue.real /work/install/bin/rexglue
cat /mgs5build/codegen_stub.log
echo "codegen_stub_exit=$rc"
echo "dry-run lines:"
ninja -C /mgs5build/build -n mgs5 2>&1 | wc -l
ninja -C /mgs5build/build -n mgs5 2>&1 | sed -n '1,6p'
