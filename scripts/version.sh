#!/usr/bin/env bash
# Compute automatic Android-like SogouOS build version, daily sequence tag,
# short git hash, and debug/release profile metadata.
#
# Examples:
#   scripts/version.sh --profile debug --format sh
#   scripts/version.sh --profile release --format json
#   scripts/version.sh --profile release --field build_id
#   scripts/version.sh --field next_tag
set -euo pipefail

SCRIPT_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
REPO_ROOT="$(cd "$SCRIPT_DIR/.." && pwd)"

PROFILE="${SOGOU_PROFILE:-debug}"
FORMAT="sh"
FIELD=""
PREFIX="${SOGOU_VERSION_PREFIX:-SE1A}"
DATE_OVERRIDE="${SOGOU_DATE_YYMMDD:-}"

while [[ $# -gt 0 ]]; do
    case "$1" in
        --profile)
            PROFILE="${2:-}"
            shift 2
            ;;
        --format)
            FORMAT="${2:-}"
            shift 2
            ;;
        --field)
            FIELD="${2:-}"
            shift 2
            ;;
        --date)
            DATE_OVERRIDE="${2:-}"
            shift 2
            ;;
        -h|--help)
            cat <<'EOF'
Usage: scripts/version.sh [--profile debug|release] [--format sh|json|plain] [--field <name>] [--date YYMMDD]

Fields:
  tag          Exact HEAD SE1A tag if tagged, else next daily sequence tag (SE1A.YYMMDD.NNN)
  next_tag     Next daily auto-incremented tag for today (SE1A.YYMMDD.NNN)
  git_hash     7-char short commit hash (with -dirty suffix if worktree is modified)
  profile      debug | release
  build_type   userdebug | user
  build_date   YYYY-MM-DD
  build_id     Full Android-like build ID: <tag>-g<hash>-<profile>
EOF
            exit 0
            ;;
        *)
            echo "Unknown option: $1" >&2
            exit 2
            ;;
    esac
done

case "$PROFILE" in
    debug)   BUILD_TYPE="userdebug" ;;
    release) BUILD_TYPE="user" ;;
    *)
        echo "Invalid profile '$PROFILE' (expected debug or release)" >&2
        exit 2
        ;;
esac

if [[ -n "$DATE_OVERRIDE" ]]; then
    if [[ ! "$DATE_OVERRIDE" =~ ^[0-9]{6}$ ]]; then
        echo "Invalid --date '$DATE_OVERRIDE' (expected YYMMDD)" >&2
        exit 2
    fi
    DATE_YYMMDD="$DATE_OVERRIDE"
    BUILD_DATE="20${DATE_YYMMDD:0:2}-${DATE_YYMMDD:2:2}-${DATE_YYMMDD:4:2}"
else
    DATE_YYMMDD="$(date -u +%y%m%d)"
    BUILD_DATE="$(date -u +%Y-%m-%d)"
fi

GIT_HASH="nogit"
DIRTY=""
EXACT_TAG=""
MAX_SEQ=0

if git -C "$REPO_ROOT" rev-parse --is-inside-work-tree >/dev/null 2>&1; then
    GIT_HASH="$(git -C "$REPO_ROOT" rev-parse --short=7 HEAD 2>/dev/null || printf 'nogit')"
    if ! git -C "$REPO_ROOT" diff --quiet --ignore-submodules HEAD -- 2>/dev/null; then
        DIRTY="-dirty"
    fi
    EXACT_TAG="$(git -C "$REPO_ROOT" tag --points-at HEAD --list "${PREFIX}.[0-9][0-9][0-9][0-9][0-9][0-9].[0-9][0-9][0-9]" 2>/dev/null | sort -V | tail -n 1 || true)"
    while IFS= read -r t; do
        [[ "$t" =~ ^${PREFIX}\.${DATE_YYMMDD}\.([0-9]{3})$ ]] || continue
        seq=$((10#${BASH_REMATCH[1]}))
        (( seq > MAX_SEQ )) && MAX_SEQ=$seq
    done < <(git -C "$REPO_ROOT" tag --list "${PREFIX}.${DATE_YYMMDD}.*" 2>/dev/null || true)
fi

NEXT_TAG="$(printf '%s.%s.%03d' "$PREFIX" "$DATE_YYMMDD" $((MAX_SEQ + 1)))"
if [[ -n "${SOGOU_TAG_OVERRIDE:-}" ]]; then
    BASE_TAG="$SOGOU_TAG_OVERRIDE"
elif [[ -n "$EXACT_TAG" ]]; then
    BASE_TAG="$EXACT_TAG"
else
    BASE_TAG="$NEXT_TAG"
fi

HASH_TAG="${GIT_HASH}${DIRTY}"
if [[ -n "${SOGOU_BUILD_ID_OVERRIDE:-}" ]]; then
    BUILD_ID="$SOGOU_BUILD_ID_OVERRIDE"
else
    BUILD_ID="${BASE_TAG}-g${HASH_TAG}-${PROFILE}"
fi

if [[ -n "$FIELD" ]]; then
    case "$FIELD" in
        tag)        printf '%s\n' "$BASE_TAG" ;;
        next_tag)   printf '%s\n' "$NEXT_TAG" ;;
        git_hash)   printf '%s\n' "$HASH_TAG" ;;
        profile)    printf '%s\n' "$PROFILE" ;;
        build_type) printf '%s\n' "$BUILD_TYPE" ;;
        build_date) printf '%s\n' "$BUILD_DATE" ;;
        build_id)   printf '%s\n' "$BUILD_ID" ;;
        *)
            echo "Unknown field: $FIELD" >&2
            exit 2
            ;;
    esac
    exit 0
fi

case "$FORMAT" in
    sh)
        printf 'SOGOU_BASE_TAG=%q\n' "$BASE_TAG"
        printf 'SOGOU_NEXT_TAG=%q\n' "$NEXT_TAG"
        printf 'SOGOU_GIT_HASH=%q\n' "$HASH_TAG"
        printf 'SOGOU_PROFILE=%q\n' "$PROFILE"
        printf 'SOGOU_BUILD_TYPE=%q\n' "$BUILD_TYPE"
        printf 'SOGOU_BUILD_DATE=%q\n' "$BUILD_DATE"
        printf 'SOGOU_BUILD_ID=%q\n' "$BUILD_ID"
        ;;
    plain)
        printf '%s\n' "$BUILD_ID"
        ;;
    json)
        printf '{"tag":"%s","next_tag":"%s","git_hash":"%s","profile":"%s","build_type":"%s","build_date":"%s","build_id":"%s"}\n' \
            "$BASE_TAG" "$NEXT_TAG" "$HASH_TAG" "$PROFILE" "$BUILD_TYPE" "$BUILD_DATE" "$BUILD_ID"
        ;;
    *)
        echo "Unknown format: $FORMAT" >&2
        exit 2
        ;;
esac
