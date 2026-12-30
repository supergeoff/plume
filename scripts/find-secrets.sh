#!/bin/sh
# Cherche une clé (préfixes dk_ ou sk-) dans le dépôt et les dossiers de données de Plume.
# N'affiche jamais la valeur trouvée : seul le fichier et la ligne sont imprimés.
# Usage : scripts/find-secrets.sh [dossier_donnees...]
set -eu
LC_ALL=C
export LC_ALL
ROOT=$(cd "$(dirname "$0")/.." && pwd)
cd "$ROOT"

PATTERN='dk_[A-Za-z0-9_-]{8,}|sk-[A-Za-z0-9_-]{8,}'
TMP=$(mktemp -d "${TMPDIR:-/tmp}/plume-secrets.XXXXXX")
trap 'rm -rf "$TMP"' EXIT INT TERM

FOUND=0

mask() {
    # Masque tout ce qui ressemble à une clé dans la sortie.
    sed -E 's/(dk_|sk-)[A-Za-z0-9_-]{8,}/\1<masque>/g'
}

scan_repo() {
    if git rev-parse --is-inside-work-tree >/dev/null 2>&1; then
        git ls-files -co --exclude-standard -z |
            while IFS= read -r -d '' f; do
                [ -f "$f" ] || continue
                grep -I -n -E "$PATTERN" -- "$f" 2>/dev/null || true
            done > "$TMP/repo.txt"
    else
        grep -R -I -n -E "$PATTERN" \
            --exclude-dir=.git --exclude-dir=build --exclude-dir=dist \
            --exclude-dir=node_modules --exclude-dir=__pycache__ \
            . > "$TMP/repo.txt" 2>/dev/null || true
    fi
    if [ -s "$TMP/repo.txt" ]; then
        echo "Clés trouvées dans le dépôt :" >&2
        mask < "$TMP/repo.txt" >&2
        FOUND=1
    fi
}

scan_dir() {
    dir=$1
    [ -d "$dir" ] || return 0
    # Le dépôt est déjà scanné proprement par scan_repo (sans .git, build ni fichiers ignorés).
    if [ "$(cd "$dir" 2>/dev/null && pwd -P)" = "$ROOT" ]; then return 0; fi
    find "$dir" -type f -print0 |
        while IFS= read -r -d '' f; do
            grep -a -n -E "$PATTERN" -- "$f" 2>/dev/null | sed "s|^|$f:|" || true
        done > "$TMP/dir.txt"
    if [ -s "$TMP/dir.txt" ]; then
        echo "Clés trouvées dans $dir :" >&2
        mask < "$TMP/dir.txt" >&2
        FOUND=1
    fi
}

scan_repo

# Dossiers de données de Plume : PLUME_DATA_DIR et les arguments sont toujours scannés.
# Les emplacements par défaut ne le sont que si PLUME_DATA_DIR n'est pas demandé.
SCAN_DEFAULT=1
if [ -n "${PLUME_DATA_DIR:-}" ]; then
    SCAN_DEFAULT=0
    scan_dir "$PLUME_DATA_DIR"
fi
for d in "$@"; do
    scan_dir "$d"
done
if [ "$SCAN_DEFAULT" -eq 1 ]; then
    scan_dir "$HOME/Library/Application Support/Plume"
    if [ -n "${APPDATA:-}" ]; then
        scan_dir "$APPDATA/Plume"
    fi
fi

if [ "$FOUND" -ne 0 ]; then
    echo "ECHEC : une clé a été trouvée (valeurs masquées)." >&2
    exit 1
fi
echo "ok: aucune clé dk_/sk- trouvée"
