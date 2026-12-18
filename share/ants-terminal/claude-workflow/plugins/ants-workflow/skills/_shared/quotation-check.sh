#!/usr/bin/env bash
# quotation-check.sh — does a lane's quotation appear verbatim in the file it
# cites? Shared by every skill that verifies a lane's quotation, at its own
# verify phase. Rationale, and the reason each normalisation is here, is in
# quotation-check.md beside this file. Read that before changing this.
#
#   usage: quotation-check.sh <subject-file> <quotation-file>
#
# A subject written git:<rev>:<path> is read from that commit with
# `git show <rev>:<path>`. The path is from the repository root; write
# ./<path> for one from the current folder. It is how a quotation of text a
# later fix removed is checked (a project, 2026-11-18).
#
# The quotation arrives as a FILE, never as an argument or a shell assignment:
# it is model-written text quoting a file that may contain anything, and a
# quotation carrying $(...) or a backquote would otherwise execute (CFG-0168).
#
# Exit status is three-valued ON PURPOSE. A caller that reads "non-zero" as
# MISS is the exact failure CFG-0163 cost us: grep exited non-zero on an
# invalid option and four present quotations were recorded as missing.
#   0  HIT   — present verbatim, after normalisation
#   1  MISS  — the search ran and the quotation is not there
#   2  ERROR — the search did not run; the result says nothing either way
set -u
set -o pipefail

say() { printf 'quotation-check: %s\n' "$1" >&2; }
die() { say "$1"; exit 2; }

# Batch mode (added 2026-08-21). The single-check contract above is unchanged;
# this is an additional form, because a run verifying 20-plus quotations paid a
# process per quotation and that cost was measured twice before it was fixed.
#
#   quotation-check.sh --batch [--quiet] <manifest>
#
# The manifest is one check per line, TAB-separated: <subject-file> <quotation-file>.
# Blank lines, lines of spaces and lines beginning with # are skipped; a CR
# before the newline is ignored. One result line per row — HIT, MISS or
# ERROR, then the two paths — so a caller reads per-row verdicts rather than
# inferring them from one status. An ERROR row's reason goes to stderr.
# --quiet prints only the MISS and ERROR rows, then one line of counts.
# Every row runs in this process. A subject is read at most once per pass
# (the first search, and the retry after a MISS) while the cache holds it.
#
# The batch exit status keeps the three-valued meaning at the level of the RUN,
# and ERROR outranks MISS deliberately: a batch where one check could not run is
# a batch whose answer is incomplete, and reporting that as "some missed" is the
# same collapse the single form refuses.
#   0  every row HIT
#   1  at least one MISS, and no ERROR
#   2  at least one row could not be checked

# Blockquote markers and their leading whitespace. These are the only markdown
# decoration stripped, and quotation-check.md § What STRIP covers says why the
# other three kinds are deliberately left alone (CFG-0166).
STRIP='s/^[[:space:]]*>\{1,\} \?//'

# Flatten to one single-spaced line, both sides, so a quotation that wraps in
# the file still matches, and trim its ends. A NUL, CR and tab count as
# whitespace (a CRLF file, a tab-indented wrap).
# Then render each [text](url) as its text, after the join so a link that wraps
# still renders (CFG-0672: a lane quotes a link as it reads, without the url).
# Bold and code-span marks are dropped on both sides: a lane quotes them as it
# reads them, without the marks (a project 2026-09-28, S3).
LINK='s/\[([^]]*)\]\([^)]*\)/\1/g'
MARK='s/\*\*//g; s/`//g'
# Trimmed after MARK, so a quotation of only marks and spaces is empty.
TRIM='s/^ +//; s/ +$//'
# A '#' or '//' comment marker, then a space or the line's end, also repeats
# on every wrapped line. It is dropped only on a retry after a MISS, so a
# quotation that keeps the markers still matches as before (CFG-0849). In the
# quotation every line loses it. In the subject only a line whose previous
# line had the same marker does: a wrapped comment's continuation. So a
# markdown heading under a paragraph keeps its '#', and joins nothing.
COMMENT='s/^[[:space:]]*\(#\{1,\}\|\/\{2,\}\)\( \|$\)//'
# shellcheck disable=SC2016  # awk's own $0, not the shell's
CONTINUED='{
  k = ""
  if (match($0, /^[[:space:]]*#+( |$)/)) k = "#"
  else if (match($0, /^[[:space:]]*\/\/+( |$)/)) k = "/"
  if (k != "" && k == pk) $0 = substr($0, RSTART + RLENGTH)
  pk = k; print
}'
flatten() {   # <file> [needle|subject]: the retry's comment rule for that side
  case ${2-} in
    needle) sed "$STRIP;$COMMENT" -- "$1" ;;
    subject) sed "$STRIP" -- "$1" | awk "$CONTINUED" ;;
    *) sed "$STRIP" -- "$1" ;;
  esac | tr -s '\000\r\t\n ' ' ' | sed -E "$LINK; $MARK; $TRIM"
}

# A git: subject is copied once into a private folder. Not /tmp: it is RAM
# on this machine.
gdir='' gn=0
git_copy() {   # <rev:path>; sets GPATH
  if [ -z "$gdir" ]; then
    local base="${XDG_CACHE_HOME:-$HOME/.cache}/quotation-check"
    if ! mkdir -p "$base" || ! gdir=$(mktemp -d "$base/XXXXXX"); then
      gdir=''; say "cannot make a folder for: git:$1"; return 2
    fi
    trap 'rm -rf "$gdir"' EXIT
  fi
  # A revision starting with '-' is an option to git: --output=<file> writes.
  case $1 in -*) say "not a revision: git:$1"; return 2 ;; esac
  gn=$((gn + 1)); GPATH=$gdir/$gn
  if ! git show "$1" > "$GPATH" 2> "$gdir/err"; then
    local why='' line
    while IFS= read -r line; do why="$why; $line"; done < "$gdir/err"
    say "git cannot read: $1$why"; return 2
  fi
}

# Flattened subjects, kept for the rows after the first that name them.
# Dropped together past HAY_CAP characters, so a long manifest cannot hold
# every subject it names at once.
declare -A HAY=() HAYC=()
held=0 HAY_CAP=$((64 * 1024 * 1024))
subject_text() {   # <subject> <path> <mode>; sets KEY, the subject's slot in HAY
  KEY="$3:$1"
  [ -z "${HAY[$KEY]+x}" ] || return 0
  local text LC_ALL=C   # C: byte counts, and a faster grep below
  text=$(flatten "$2" "$3") || { say "could not read subject file: $1"; return 2; }
  if [ $((held + ${#text})) -gt "$HAY_CAP" ]; then HAY=(); held=0; fi
  HAY[$KEY]=$text; held=$((held + ${#text}))
}
found() {   # <needle>: grep's own status over HAY[KEY]; no temp file, no pipe status
  LC_ALL=C grep -qF -- "$1" < <(printf '%s\n' "${HAY[$KEY]}")
}

check() {   # <subject> <quotation-file>: 0 HIT, 1 MISS, 2 ERROR (reason on stderr)
  local subj=$1 q=$2 path needle rc
  if [ -z "${HAYC[$subj]+x}" ]; then
    case $subj in
      git:*) git_copy "${subj#git:}" || return 2; path=$GPATH ;;
      *) path=$subj
         [ -f "$path" ] && [ -r "$path" ] || { say "cannot read subject file: $subj"; return 2; } ;;
    esac
    HAYC[$subj]=$path
  fi
  path=${HAYC[$subj]}
  [ -f "$q" ] && [ -r "$q" ] || { say "cannot read quotation file: $q"; return 2; }
  needle=$(flatten "$q")
  [ -n "$needle" ] || { say "quotation file is empty after normalisation: $q"; return 2; }
  subject_text "$subj" "$path" "" || return 2
  found "$needle"; rc=$?
  if [ "$rc" -eq 1 ]; then
    needle=$(flatten "$q" needle)
    # A quotation that was nothing but markers stays a MISS.
    [ -n "$needle" ] || return 1
    subject_text "$subj" "$path" subject || return 2
    found "$needle"; rc=$?
  fi
  case $rc in 0|1) return "$rc" ;; *) say "grep failed on: $q"; return 2 ;; esac
}

if [ "${1-}" = "--batch" ]; then
  quiet=
  [ "${2-}" = "--quiet" ] && { quiet=1; shift; }
  [ "$#" -eq 2 ] || die "usage: quotation-check.sh --batch [--quiet] <manifest>"
  manifest=$2
  [ -r "$manifest" ] || die "cannot read manifest: $manifest"
  # A relative path not found from here is read from the manifest's own
  # folder, so a manifest written beside its quotes works from anywhere
  # (a project, 2026-11-18: 40 rows of ERROR from another folder).
  mdir=$(dirname -- "$manifest")
  near() { NEAR=$1; case $1 in /*) ;; *) [ -r "$1" ] || [ ! -r "$mdir/$1" ] || NEAR=$mdir/$1 ;; esac; }
  nh=0 nm=0 ne=0
  # "|| [ -n ... ]" keeps a last row that has no trailing newline.
  while IFS=$'\t' read -r bfile bq rest || [ -n "${bfile:-}" ]; do
    bfile=${bfile%$'\r'} bq=${bq%$'\r'} rest=${rest%$'\r'}
    case $bfile in *[![:space:]]*) ;; *) continue ;; esac
    case $bfile in '#'*) continue ;; esac
    if [ -z "${bq:-}" ]; then
      printf 'ERROR\t%s\t(no quotation file on this line)\n' "$bfile"; ne=$((ne + 1)); continue
    fi
    if [ -n "${rest:-}" ]; then
      printf 'ERROR\t%s\t%s\t(more than two fields)\n' "$bfile" "$bq"; ne=$((ne + 1)); continue
    fi
    near "$bq"; bq=$NEAR
    case $bfile in git:*) ;; *) near "$bfile"; bfile=$NEAR ;; esac
    check "$bfile" "$bq"
    case $? in
      0) nh=$((nh + 1)); [ -n "$quiet" ] || printf 'HIT\t%s\t%s\n' "$bfile" "$bq" ;;
      1) nm=$((nm + 1)); printf 'MISS\t%s\t%s\n' "$bfile" "$bq" ;;
      *) ne=$((ne + 1)); printf 'ERROR\t%s\t%s\n' "$bfile" "$bq" ;;
    esac
  done < "$manifest"
  [ -z "$quiet" ] || printf '%d HIT, %d MISS, %d ERROR\n' "$nh" "$nm" "$ne"
  if [ "$ne" -gt 0 ]; then exit 2; elif [ "$nm" -gt 0 ]; then exit 1; else exit 0; fi
fi

[ "$#" -eq 2 ] || die "usage: quotation-check.sh <subject-file> <quotation-file>
       quotation-check.sh --batch [--quiet] <manifest>"
check "$1" "$2"
