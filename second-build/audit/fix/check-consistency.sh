#!/usr/bin/env bash
#
# check-consistency.sh - verifica la consistencia documental del second-build
# tras aplicar las correcciones de docs-consistency.md.
#
# Uso: ./second-build/audit/fix/check-consistency.sh
# Salida: una línea OK/FAIL/INFO por comprobación; exit 1 si hay algún FAIL.
#
# No modifica nada: sólo lee documentos y el árbol src/tests.

set -uo pipefail

cd "$(dirname "$0")/../../.." || exit 1

fails=0
pass() { echo "OK   $*"; }
fail() { echo "FAIL $*"; fails=$((fails + 1)); }
info() { echo "INFO $*"; }

echo "== Conteo de archivos =="
n_second=$(find second-build/src/tests -maxdepth 1 -type f | wc -l)
n_first=$(find first-build/src/tests -maxdepth 1 -type f | wc -l)
echo "second-build/src/tests: $n_second archivos"
echo "first-build/src/tests:  $n_first archivos"
if [ "$n_second" -gt "$n_first" ]; then
    pass "second-build tiene más archivos que first-build"
else
    fail "conteo inesperado ($n_second <= $n_first)"
fi

echo
echo "== tests-new.txt =="
n_new=0
n_new_ok=0
while IFS= read -r f; do
    [ -z "$f" ] && continue
    n_new=$((n_new + 1))
    if [ -f "second-build/src/tests/$f" ] || [ -f "second-build/src/abi/$f" ]; then
        n_new_ok=$((n_new_ok + 1))
        pass "existe $f (src/tests o src/abi)"
    else
        fail "falta $f en src/tests y src/abi"
    fi
done < second-build/tests-new.txt
echo "entradas: $n_new, existentes: $n_new_ok"
if [ "$n_new" -eq "$n_new_ok" ] && [ "$n_new" -ge 9 ]; then
    pass "tests-new.txt: $n_new entradas, todas existen"
else
    fail "tests-new.txt: $n_new entradas, $n_new_ok existen (se espera >=9 y todas existentes)"
fi

echo
echo "== Números de tests (144/59 first-build y 128/59 second-build tienen evidencia) =="
for doc in README.md TESIS.md second-build/README.md second-build/MANIFEST.txt; do
    if [ ! -f "$doc" ]; then
        fail "falta $doc"
        continue
    fi
    bad=$(grep -oE "[0-9]+( tests)? (passed|disabled)" "$doc" \
          | grep -vE "^(144( tests)? passed|128( tests)? passed|59( tests)? disabled)$" || true)
    if [ -n "$bad" ]; then
        fail "$doc contiene números sin evidencia: $(echo "$bad" | tr '\n' ' ')"
    else
        pass "$doc no contiene números de tests sin evidencia"
    fi
done
grep -q "144 tests passed" TESIS.md \
    && pass "TESIS.md cita 144 tests passed" \
    || fail "TESIS.md no cita 144 tests passed"
grep -q "144 tests" README.md \
    && pass "README.md cita 144 tests" \
    || fail "README.md no cita 144 tests"
grep -q "144 passed, 59 disabled" second-build/MANIFEST.txt \
    && pass "MANIFEST cita 144/59 como evidencia de first-build" \
    || fail "MANIFEST no cita 144/59 como evidencia de first-build"

echo
echo "== README del second-build: rutas src/tests mencionadas =="
for p in $(grep -oE "src/tests/[A-Za-z0-9_.-]+" second-build/README.md | sort -u); do
    if [ -f "second-build/$p" ]; then
        pass "menciona $p y existe"
    else
        fail "menciona $p y no existe"
    fi
done

echo
echo "== MANIFEST: sin artefactos inventados =="
if grep -qE "sha256|[0-9]+ bytes" second-build/MANIFEST.txt; then
    fail "MANIFEST publica hashes/tamaños de artefactos que no están en second-build/"
else
    pass "MANIFEST no publica hashes ni tamaños de artefactos"
fi
for a in kernel-x86_64-pc99 sel4test-driver-image-x86_64-pc99; do
    if [ -f "second-build/$a" ]; then
        info "artefacto presente: $a"
    else
        pass "no hay artefacto $a (y el MANIFEST no lo inventa)"
    fi
done

echo
echo "== Configuración del kernel =="
if grep -qE "MODULE_SIG_FORCE=y|lockdown=confidentiality|373 syscall gates enabled|all 373" second-build/README.md second-build/MANIFEST.txt; then
    fail "README/MANIFEST afirma configuraciones que no están en el árbol"
else
    pass "sin afirmaciones de 373 gates / MODULE_SIG_FORCE / lockdown"
fi
added=$(diff first-build/config/kernel-gen_config.h second-build/config/kernel-gen_config.h | grep -c '^>' || true)
if [ "$added" -eq 3 ]; then
    pass "kernel-gen_config.h agrega 3 defines sobre first-build"
else
    fail "kernel-gen_config.h agrega $added defines (esperado 3)"
fi

echo
echo "== Resumen =="
if [ "$fails" -eq 0 ]; then
    echo "RESULTADO: PASS (0 fallos)"
    exit 0
else
    echo "RESULTADO: FAIL ($fails fallos)"
    exit 1
fi
