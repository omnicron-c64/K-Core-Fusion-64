#!/bin/sh
# Run every Lorenz test PRG on the PC build; one line per test in build/lorenz-host.txt
R="../../C64 ROMs"; B=build/machine; OUT=build/lorenz-out; mkdir -p $OUT
ls build/lorenz/*.prg | xargs -P 8 -I{} sh -c '
  n=$(basename "{}" .prg)
  "'$B'/host_kawari.exe" "'"$R"'" 60000 /dev/null --prg "{}" --type "RUN|" --until "LOAD ERROR|RIGHT|?SYNTAX|BREAK" > "'$OUT'/$n.txt" 2>&1'
for f in $OUT/*.txt; do
  n=$(basename $f .txt)
  if grep -q "exitcode=0" $f || { grep -q " - OK" $f && grep -q "LOAD ERROR" $f; }; then r=PASS
  elif grep -q "exitcode=" $f; then r=FAIL
  elif grep -q "RIGHT" $f; then r=FAIL
  elif grep -q "jammed=1" $f; then r=JAM
  else r=UNKNOWN; fi
  echo "$r $n"
done | sort > build/lorenz-host.txt
