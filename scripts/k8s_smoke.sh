#!/usr/bin/env bash
# Deploy to the current cluster and prove that both workloads work.
set -euo pipefail
cd "$(dirname "$0")/.."

kubectl apply -k deploy/k8s
trap 'kubectl get pods; kubectl describe pods -l app=memanalyzer | tail -20' ERR
kubectl rollout status deployment/memanalyzer --timeout=180s
kubectl wait --for=condition=complete job/memanalyzer-kernel --timeout=300s
kubectl logs job/memanalyzer-kernel | tail -10

kubectl port-forward service/memanalyzer 18080:80 >/dev/null &
forward=$!
trap 'kill $forward 2>/dev/null || true' EXIT
for _ in $(seq 30); do
    curl -sf -o /dev/null http://127.0.0.1:18080/ && break
    sleep 1
done
curl -sf http://127.0.0.1:18080/kernel.html | grep -q 'sched_reap_task'
curl -sf http://127.0.0.1:18080/kernel-trace.json | python3 scripts/check_kernel.py /dev/stdin
echo "k8s smoke test passed"
