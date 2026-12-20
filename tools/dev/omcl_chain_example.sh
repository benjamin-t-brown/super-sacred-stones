cd /c/progs/super-sacred-stones
for t in R10-03 R10-04; do
  echo "=== $t start $(date +%T)"
  python /c/progs/omcl/omcl.py run --task $t --implementor-runner claude --reviewer-runner codex --timeout 5400 --auto-commit > <scratch>/$t.log 2>&1
  st=$(python -c "import json;q=json.load(open('.omcl/queue.json',encoding='utf-8'));print([x['status'] for x in q['tasks'] if x['id']=='$t'][0])")
  echo "=== $t $st $(date +%T)"
  [ "$st" = "done" ] || break
done
