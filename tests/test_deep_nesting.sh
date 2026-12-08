#!/bin/sh
# Source nested deeper than MCS_COMPILE_MAX_DEPTH is a compile error, not a native stack
# overflow: deep parentheses, a long `else if` chain, a long left-deep `+` chain and a long
# member chain (loops in the parser, recursion in constant folding and code generation).
# Moderate nesting still compiles and runs.   sh tests/test_deep_nesting.sh ./mcs
MCS=${1:-./mcs}
TMP=${TMPDIR:-/tmp}/mcs_deep.$$
mkdir -p "$TMP"
trap 'rm -rf "$TMP"' EXIT
fail=0
gen() { # <file> <kind> <n>   (printf per piece: no quadratic string building)
    awk -v kind="$2" -v n="$3" 'BEGIN {
        if (kind == "parens") {
            printf "int x = "; for (i = 0; i < n; i++) printf "("; printf "1"; for (i = 0; i < n; i++) printf ")"
            print ";"; print "Console.WriteLine(\"ran \" + x);"
        } else if (kind == "elseif") {
            print "int v = 3; int r = 0;"; printf "if (v == 0) r = 0;"
            for (i = 1; i < n; i++) printf " else if (v == %d) r = %d;", i, i
            print ""; print "Console.WriteLine(\"ran \" + r);"
        } else if (kind == "plus") {
            printf "int y = 1; int x = 0"; for (i = 0; i < n; i++) printf " + y"
            print ";"; print "Console.WriteLine(\"ran \" + x);"
        } else {
            print "class N { public N Next; public int V = 7; public N() { Next = this; } }"
            printf "var n = new N(); int x = n"; for (i = 0; i < n; i++) printf ".Next"
            print ".V;"; print "Console.WriteLine(\"ran \" + x);"
        }
    }' > "$1"
}
for kind in parens elseif plus member; do
    gen "$TMP/deep_$kind.cs" "$kind" 100000
    "$MCS" "$TMP/deep_$kind.cs" > "$TMP/out.txt" 2>&1
    rc=$?
    if [ $rc -eq 2 ] && grep -q "nested too deeply" "$TMP/out.txt"; then echo "PASS deep $kind: compile error"
    else echo "FAIL deep $kind (exit $rc):"; head -c 400 "$TMP/out.txt"; echo; fail=1; fi
    gen "$TMP/ok_$kind.cs" "$kind" 100
    if "$MCS" "$TMP/ok_$kind.cs" 2>&1 | grep -q '^ran '; then echo "PASS moderate $kind: runs"
    else echo "FAIL moderate $kind no longer compiles:"; "$MCS" "$TMP/ok_$kind.cs" 2>&1 | head -c 300; echo; fail=1; fi
done
exit $fail
