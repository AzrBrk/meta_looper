#!/usr/bin/env bash
# 把 AGENTS.md 里"能被文本判定"的硬红线变成一条命令。
# 默认只检查本次改动的**新增行**（历史遗留不阻塞），--all 才扫全仓库。
#
# 用法：
#   tools/check_rules.sh          # 只查 git diff 新增行 + 未跟踪文件
#   tools/check_rules.sh --all    # 全仓库体检（只报告，不当作闸门）
#   tools/check_rules.sh --staged # 只查 git index
#
# 退出码：0 无硬违规；1 有硬违规（软提示不影响退出码）。
set -uo pipefail
cd "$(git rev-parse --show-toplevel)" || exit 2

MODE="${1:-}"
TMP="$(mktemp)"
trap 'rm -f "$TMP"' EXIT

CODE_GLOB=('*.hpp' '*.h' '*.cpp' '*.cc' '*.cxx')
EXEMPT_RE='^(bench/|looper_core/)'   # bench 对照属规则1 明确豁免；looper_core 是旧快照

if [ "$MODE" = "--all" ]; then
  git ls-files -- "${CODE_GLOB[@]}" | grep -Ev "$EXEMPT_RE" | while IFS= read -r f; do
    awk -v f="$f" '{ print f ":" NR ":" $0 }' "$f"
  done > "$TMP"
else
  DIFF_ARGS=(-U0 --no-color -- "${CODE_GLOB[@]}")
  [ "$MODE" = "--staged" ] && DIFF_ARGS=(--cached "${DIFF_ARGS[@]}")
  git diff "${DIFF_ARGS[@]}" | awk '
    /^\+\+\+ b\// { f = substr($0, 7); next }
    /^@@/         { if (match($0, /\+[0-9]+/)) n = substr($0, RSTART + 1, RLENGTH - 1) + 0; next }
    /^\+/         { print f ":" n ":" substr($0, 2); n++ }
  ' | grep -Ev "$EXEMPT_RE" >> "$TMP" 2>/dev/null
  # 未跟踪的新文件按"整文件是新增行"处理
  git ls-files --others --exclude-standard -- "${CODE_GLOB[@]}" | grep -Ev "$EXEMPT_RE" |
    while IFS= read -r f; do
      awk -v f="$f" '{ print f ":" NR ":" $0 }' "$f"
    done >> "$TMP"
fi

if [ ! -s "$TMP" ]; then
  echo "没有可检查的新增代码行（工作树干净或只改了文档）。"
  [ "$MODE" = "" ] && echo "要全仓库体检：tools/check_rules.sh --all"
  exit 0
fi

FAIL=0
# 硬红线：规则号 | PCRE | 说明
HARD=(
  $'1\tstd::tuple(?!_(size|element))\t禁用 std::tuple（规则1，tuple-like 适配除外）'
  $'1\t\\b(tuple_cat|make_tuple)\\b\t禁用 tuple 组件（规则1）'
  $'1\tstd::apply\\b\t禁用 std::apply（规则1）'
  $'1\tstd::variant\\b\t禁用 std::variant，异构结构用 TSAR（规则1）'
  $'3\tstd::conditional_t\\b\t禁用 std::conditional_t，用 select_if_t（规则3）'
  $'8\t\\[[&]?\\]<(class|typename)\\s*\\.\\.\\.\\s*\\w+>\\(\\s*exp_list<\\w+\\.\\.\\.>\\s*\\)\t规则8：把逻辑包成 lambda 再展开；逻辑该写在 for_each 回调里（确属 ostream 摊整包时加 // for-each-ok: 原因）'
)
# 软提示：不判死，但必须在本轮回复里解释
SOFT=(
  $'8\tstd::(make_)?index_sequence\\w*\t规则8：下标遍历该用 for_each / stream.index()'
  $'2\tconstexpr\\s+struct\\b\t规则2：flags 只能是单个 u64，不能是 constexpr 结构体'
  $'6\tnamespace\\s+detail\\b\t规则6：新增 detail 实现，需说明现有原语为何不够'
)

hit() {
  local pat="$1"
  # 整行注释里提到禁用词不算违规；带 // for-each-ok: 的行是显式豁免
  grep -P "$pat" "$TMP" 2>/dev/null |
    grep -Pv ':[0-9]+:[[:space:]]*//' | grep -vF '// for-each-ok:' |
    sed -E 's/^([^:]+):([0-9]+):[[:space:]]*(.*)$/  \1:\2  \3/' | head -12
}

echo "== 检查范围：${MODE:-本次新增行} =="
for row in "${HARD[@]}"; do
  IFS=$'\t' read -r rule pat label <<<"$row"
  if out=$(hit "$pat") && [ -n "$out" ]; then
    echo
    echo "✗ [$label]"
    echo "$out"
    FAIL=1
  fi
done
for row in "${SOFT[@]}"; do
  IFS=$'\t' read -r rule pat label <<<"$row"
  if out=$(hit "$pat") && [ -n "$out" ]; then
    echo
    echo "⚠ [$label]"
    echo "$out"
  fi
done

if [ "$FAIL" -eq 1 ]; then
  echo
  echo "结果：有硬违规，改完再提交。"
  exit 1
fi
echo
echo "结果：无硬违规。"
