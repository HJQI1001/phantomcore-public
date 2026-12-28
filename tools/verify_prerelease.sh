#!/usr/bin/env bash
# =============================================================================
# verify_prerelease.sh —— 测试 shtouq 发布前 5 项强制检查（静态，只读仓库）
#   检查 1：死代码与未授权字体扫描（未被引用文件/函数启发式 + .ttf/.otf/.woff/.woff2 字体文件）
#   检查 2：废弃测试路由 / 占位代码 / TODO / FIXME / 写死假数据；N-01~N-09 无占位目录
#   检查 3：中文注释齐全抽查（native/ 与 app/src/ 下每个 .c/.h/.kt/.S 是否含中文注释）
#   检查 4：开源许可证扫描 & GPLv2 隔离核查（LICENSE/NOTICE/Gradle/CMake/头文件；e2fsprogs 等不得链接进核心引擎）
#   检查 5：漏洞与秘密扫描（硬编码 token/key/password、不安全 C 调用 strcpy/sprintf/gets 等、debuggable、allowBackup）
# 不修改仓库任何文件。启发式结果标 REVIEW 需人工确认；明确违规标 FAIL。
# =============================================================================
set -euo pipefail
PRERELEASE_DIR="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
source "$PRERELEASE_DIR/qa/common.sh"

init_evidence PRERELEASE
collect_meta "$EVDIR"

if [[ ! -d "$REPO" ]]; then block "仓库存在" "$REPO 不存在"; finish_item; fi
if [[ ! -d "$REPO/native" && ! -d "$REPO/app" ]]; then
  block "开发源码已交付" "仓库中尚无 app/ 与 native/（开发未交付），5 项检查无法执行"
  finish_item
fi

# 源码文件清单（排除构建产物与 .git）
SRC_LIST="$EVDIR/source_files.txt"
( cd "$REPO" && find . \( -path ./.git -o -path '*/build' -o -path ./.gradle -o -path '*/.cxx' \) -prune -o -type f -print | sed 's|^\./||' | sort ) > "$SRC_LIST"
CODE_GLOBS=(--include='*.c' --include='*.h' --include='*.S' --include='*.kt' --include='*.java')

# ======================= 检查 1：死代码与未授权字体 =======================
# 1.1 字体文件：仓库内出现字体文件即需授权证明；无授权记录按未授权处理
( cd "$REPO" && find . -path ./.git -prune -o -type f \( -iname '*.ttf' -o -iname '*.otf' -o -iname '*.woff' -o -iname '*.woff2' -o -iname '*.ttc' \) -print ) > "$EVDIR/c1_fonts.txt" || true
if [[ -s "$EVDIR/c1_fonts.txt" ]]; then
  if ( cd "$REPO" && grep -rqiE 'font.*(license|授权)|OFL|SIL Open Font' --include='LICENSE*' --include='NOTICE*' --include='*.md' . 2>/dev/null ); then
    review "检查1 字体文件授权" "发现字体文件，仓库有疑似字体许可证说明，需人工核对：$(tr '\n' ' ' < "$EVDIR/c1_fonts.txt")"
  else
    fail "检查1 字体文件授权" "发现字体文件且无授权说明：$(tr '\n' ' ' < "$EVDIR/c1_fonts.txt")"
  fi
else
  pass "检查1 无字体文件（无未授权字体风险）" "0 个"
fi

# 1.2 未被引用的源文件（启发式）：.c/.kt 文件名或其中定义的主要符号在其他文件中从未出现
python3 - "$REPO" "$SRC_LIST" > "$EVDIR/c1_unused_files.txt" <<'PY' || true
import os,sys,re
repo,lst=sys.argv[1],sys.argv[2]
files=[l.strip() for l in open(lst) if l.strip()]
texts={}
for f in files:
    if f.endswith(('.c','.h','.S','.kt','.java','.kts','.cmake','.txt','.xml','.sh')):
        try: texts[f]=open(os.path.join(repo,f),errors='ignore').read()
        except Exception: pass
build=' '.join(v for k,v in texts.items() if k.endswith(('.kts','.cmake')) or os.path.basename(k)=='CMakeLists.txt')
for f in sorted(texts):
    if not f.endswith(('.c','.kt','.java')): continue
    if not (f.startswith('native/') or f.startswith('app/src/')): continue
    base=os.path.splitext(os.path.basename(f))[0]
    refs=0
    for g,t in texts.items():
        if g==f: continue
        if re.search(r'\b'+re.escape(base)+r'\b', t): refs+=1
    inbuild = base in build or os.path.basename(f) in build
    if refs==0 and not inbuild:
        print('UNUSED?', f)
PY
if [[ -s "$EVDIR/c1_unused_files.txt" ]]; then review "检查1 疑似未引用源文件" "$(wc -l < "$EVDIR/c1_unused_files.txt") 个，见 c1_unused_files.txt"
else pass "检查1 疑似未引用源文件" "0 个"; fi

# 1.3 未被调用的函数（启发式）：定义了 static 函数但名字只出现一次
python3 - "$REPO" "$SRC_LIST" > "$EVDIR/c1_unused_functions.txt" <<'PY' || true
import os,sys,re
repo,lst=sys.argv[1],sys.argv[2]
files=[l.strip() for l in open(lst) if l.strip() and l.strip().startswith(('native/','app/src/'))]
allt={}
for f in files:
    if f.endswith(('.c','.h','.S','.kt','.java')):
        try: allt[f]=open(os.path.join(repo,f),errors='ignore').read()
        except Exception: pass
joined='\n'.join(allt.values())
pat_c=re.compile(r'^\s*static\s+[\w\s\*]+?\b(\w+)\s*\([^;]*\)\s*\{', re.M)
pat_kt=re.compile(r'\b(?:private|internal)\s+fun\s+(\w+)\s*\(')
for f,t in sorted(allt.items()):
    names=set(pat_c.findall(t)) if f.endswith('.c') else set(pat_kt.findall(t)) if f.endswith('.kt') else set()
    for n in sorted(names):
        if n in ('if','for','while','switch','return'): continue
        if len(re.findall(r'\b'+re.escape(n)+r'\b', joined))<=1:
            print('UNUSED_FN?', f, n)
PY
if [[ -s "$EVDIR/c1_unused_functions.txt" ]]; then review "检查1 疑似未调用函数" "$(wc -l < "$EVDIR/c1_unused_functions.txt") 个，见 c1_unused_functions.txt"
else pass "检查1 疑似未调用函数" "0 个"; fi

# ======================= 检查 2：废弃测试路由 / 占位 / TODO / 假数据 =======================
( cd "$REPO" && grep -rnE 'TODO|FIXME|XXX\b|HACK\b|STUB|placeholder|占位|待实现|not implemented|NotImplemented' app native tools "${CODE_GLOBS[@]}" --include='*.xml' --include='*.sh' 2>/dev/null ) > "$EVDIR/c2_todo_raw.txt" || true
ALLOW_FILE="$PRERELEASE_DIR/verify_prerelease.allow"
python3 - "$ALLOW_FILE" "$EVDIR/c2_todo_raw.txt" "$EVDIR/c2_todo.txt" "$EVDIR/c2_todo_allowed.txt" <<'PY'
import sys

allow_path, raw_path, out_bad, out_ok = sys.argv[1:5]
excluded_exact = {"tools/verify_prerelease.sh", "tools/verify_prerelease.allow"}
allow = set()
try:
    with open(allow_path, "r", encoding="utf-8") as af:
        for line in af:
            s = line.rstrip("\r\n")
            if not s or "\t" not in s:
                continue
            rel, text = s.split("\t", 1)
            allow.add((rel, text))
except FileNotFoundError:
    pass

bad, ok = [], []
with open(raw_path, "r", encoding="utf-8", errors="replace") as rf:
    for line in rf:
        s = line.rstrip("\r\n")
        parts = s.split(":", 2)
        if len(parts) < 3:
            bad.append(s)
            continue
        rel, _, text = parts
        if rel in excluded_exact:
            continue
        if (rel, text) in allow:
            ok.append(s)
        else:
            bad.append(s)

with open(out_bad, "w", encoding="utf-8") as bf:
    for x in bad:
        bf.write(x + "\n")
with open(out_ok, "w", encoding="utf-8") as of:
    for x in ok:
        of.write(x + "\n")
PY
C2_ALLOW_N="$(wc -l < "$EVDIR/c2_todo_allowed.txt" | tr -dc '0-9')"
if [[ -s "$EVDIR/c2_todo.txt" ]]; then fail "检查2 无 TODO/FIXME/占位/未实现标记" "$(wc -l < "$EVDIR/c2_todo.txt") 处（已豁免 ${C2_ALLOW_N:-0} 处），见 c2_todo.txt"
else pass "检查2 无 TODO/FIXME/占位/未实现标记" "0 处（已精确豁免 ${C2_ALLOW_N:-0} 处，见 c2_todo_allowed.txt）"; fi

# 调试/测试路由：仅调试用的 Activity、deeplink、隐藏入口
( cd "$REPO" && grep -rnE 'debug[_/]?(route|page|entry|menu)|test[_/]?route|android:pathPrefix="/debug|DebugActivity|TestActivity' app/src 2>/dev/null ) > "$EVDIR/c2_debug_routes.txt" || true
if [[ -s "$EVDIR/c2_debug_routes.txt" ]]; then review "检查2 废弃测试路由/调试入口" "$(wc -l < "$EVDIR/c2_debug_routes.txt") 处，见 c2_debug_routes.txt，需确认是否废弃"
else pass "检查2 废弃测试路由/调试入口" "0 处"; fi

# 写死假数据：mock/fake/dummy/写死 等
( cd "$REPO" && grep -rniE '\b(mock|fake|dummy|hardcod|写死|假数据|canned)\b|fake_|mock_' app/src native "${CODE_GLOBS[@]}" 2>/dev/null ) > "$EVDIR/c2_fake_data.txt" || true
if [[ -s "$EVDIR/c2_fake_data.txt" ]]; then review "检查2 疑似写死假数据" "$(wc -l < "$EVDIR/c2_fake_data.txt") 处，见 c2_fake_data.txt，需人工确认"
else pass "检查2 疑似写死假数据" "0 处"; fi

# N-01~N-09 不建占位目录（M3-1b 已按 PHASE3_ARCH 立项 app/.../ksu/；Phase 4 已按 PHASE4_ARCH 立项 app/.../fusion/ 与 app/.../bridge/，其余未立项目录仍拦截）
( cd "$REPO" && find app native -type d 2>/dev/null ) | grep -iE '(^|/)(zygisk|overlay|overlayfs|fastboot|recovery|coherence|hal|gpu_probe|system_server|launcher|surfaceflinger|zygote)(/|$)' > "$EVDIR/c2_n_placeholder_dirs.txt" || true
( cd "$REPO" && grep -rniE 'system_server|surfaceflinger|zygote64|launcher' app/src native --include='*.kt' --include='*.c' --include='*.h' 2>/dev/null ) > "$EVDIR/c2_phase1_out_of_scope_symbols.txt" || true
if [[ -s "$EVDIR/c2_n_placeholder_dirs.txt" ]]; then fail "检查2 N-01~N-09 无占位目录" "见 c2_n_placeholder_dirs.txt"
else pass "检查2 N-01~N-09 无占位目录" "0 个"; fi
if [[ -s "$EVDIR/c2_phase1_out_of_scope_symbols.txt" ]]; then review "检查2 无 system_server/Launcher 等门槛外占位代码" "$(wc -l < "$EVDIR/c2_phase1_out_of_scope_symbols.txt") 处提及，见 c2_phase1_out_of_scope_symbols.txt"
else pass "检查2 无 system_server/Launcher 等门槛外占位代码" "0 处"; fi

# ======================= 检查 3：中文注释齐全 =======================
python3 - "$REPO" "$SRC_LIST" > "$EVDIR/c3_no_chinese_comments.txt" <<'PY' || true
import os,sys,re
repo,lst=sys.argv[1],sys.argv[2]
cjk=re.compile(r'[\u4e00-\u9fff]')
def comments(text, kind):
    out=[]
    if kind=='c':
        out+=re.findall(r'/\*.*?\*/', text, re.S)
        out+=re.findall(r'//[^\n]*', text)
        out+=re.findall(r'^\s*[#@]\s*[^\n]*', text, re.M)  # 汇编注释
    else:
        out+=re.findall(r'/\*.*?\*/', text, re.S)
        out+=re.findall(r'//[^\n]*', text)
    return '\n'.join(out)
total=0
for l in open(lst):
    f=l.strip()
    if not (f.startswith('native/') or f.startswith('app/src/')): continue
    if not f.endswith(('.c','.h','.kt','.S','.java')): continue
    total+=1
    t=open(os.path.join(repo,f),errors='ignore').read()
    c=comments(t,'kt' if f.endswith(('.kt','.java')) else 'c')
    if not cjk.search(c):
        print(f)
print('# total_checked=%d'%total, file=sys.stderr)
PY
C3_TOTAL="$(cd "$REPO" && grep -E '^(native/|app/src/)' "$SRC_LIST" | grep -cE '\.(c|h|kt|S|java)$' || true)"
C3_MISS="$(grep -vc '^#' "$EVDIR/c3_no_chinese_comments.txt" || true)"
if [[ "${C3_TOTAL:-0}" == 0 ]]; then block "检查3 中文注释齐全" "native/ 与 app/src/ 下没有 .c/.h/.kt 文件"
elif [[ "${C3_MISS:-0}" == 0 ]]; then pass "检查3 中文注释齐全" "$C3_TOTAL 个文件均含中文注释"
else fail "检查3 中文注释齐全" "$C3_TOTAL 个文件中 $C3_MISS 个无中文注释，见 c3_no_chinese_comments.txt"; fi

# ======================= 检查 4：许可证与 GPLv2 隔离 =======================
ls -la "$REPO" > "$EVDIR/c4_repo_root.txt" 2>&1 || true
if ls "$REPO"/LICENSE* >/dev/null 2>&1; then pass "检查4 存在 LICENSE" "$(ls "$REPO"/LICENSE* | xargs -n1 basename | tr '\n' ' ')"
else fail "检查4 存在 LICENSE" "仓库根目录无 LICENSE（本项目自研代码采用 MITNC-1.0；第三方见 NOTICE）"; fi
( cd "$REPO" && grep -rniE 'SPDX-License-Identifier|Licensed under|GNU General Public License|GPL-[23]|LGPL|Apache License|BSD|MIT License' \
    --include='*.c' --include='*.h' --include='*.S' --include='*.kt' --include='*.kts' --include='*.cmake' --include='CMakeLists.txt' --include='LICENSE*' --include='NOTICE*' --include='*.toml' . 2>/dev/null | grep -v '^./.git/' ) > "$EVDIR/c4_license_mentions.txt" || true
# GPL 头文件出现在核心代码中
grep -E '^(native|app)/' "$EVDIR/c4_license_mentions.txt" | grep -iE 'GNU General Public License|GPL-[23]|LGPL' | grep -viE 'Linux-syscall-note|WITH Linux' > "$EVDIR/c4_gpl_in_core.txt" || true
if [[ -s "$EVDIR/c4_gpl_in_core.txt" ]]; then fail "检查4 核心代码无 GPL/LGPL 许可证头" "见 c4_gpl_in_core.txt"
else pass "检查4 核心代码无 GPL/LGPL 许可证头" "0 处（Linux UAPI 的 GPL-2.0 WITH Linux-syscall-note 除外）"; fi

# GPLv2 工具（e2fsprogs/debugfs 等）不得链接进核心引擎：查 CMake/Gradle 链接项与源码 include
( cd "$REPO" && grep -rnE 'e2fsprogs|libext2fs|libe2p|ext2fs\.h|-lext2fs|debugfs' native app --include='CMakeLists.txt' --include='*.cmake' --include='*.kts' --include='*.c' --include='*.h' --include='*.kt' 2>/dev/null ) > "$EVDIR/c4_gpl_link.txt" || true
if [[ -s "$EVDIR/c4_gpl_link.txt" ]]; then fail "检查4 GPLv2 工具未链接进核心引擎" "native/app 中引用 e2fsprogs 相关内容，见 c4_gpl_link.txt"
else pass "检查4 GPLv2 工具未链接进核心引擎" "native/app 构建与源码 0 处引用 e2fsprogs"; fi
# APK 内是否打包了 GPL 工具二进制
APK_PATH="$(find_apk || true)"
if [[ -n "$APK_PATH" ]]; then
  unzip -l "$APK_PATH" > "$EVDIR/c4_apk_list.txt" 2>&1 || true
  if grep -qiE 'e2fsck|debugfs|mke2fs|libext2fs' "$EVDIR/c4_apk_list.txt"; then review "检查4 APK 未打包 GPLv2 工具" "APK 列表含 e2fsprogs 相关文件，需确认是否独立进程调用且附许可证"
  else pass "检查4 APK 未打包 GPLv2 工具" "$(basename "$APK_PATH")"; fi
  # 动态依赖：核心 .so 的 NEEDED
  if command -v readelf >/dev/null 2>&1 || command -v llvm-readelf >/dev/null 2>&1; then
    RE=readelf; command -v readelf >/dev/null 2>&1 || RE=llvm-readelf
    TX="$EVDIR/apk_libs_for_license"; rm -rf "$TX"; mkdir -p "$TX"; unzip -q -o "$APK_PATH" 'lib/*' -d "$TX" 2>/dev/null || true
    : > "$EVDIR/c4_needed.txt"
    find "$TX" -type f -name '*.so' | while read -r so; do echo "== ${so#$TX/}"; "$RE" -dW "$so" 2>/dev/null | grep NEEDED || true; done >> "$EVDIR/c4_needed.txt"
    if grep -qiE 'ext2fs|e2p' "$EVDIR/c4_needed.txt"; then fail "检查4 核心 .so 无 GPLv2 动态依赖" "见 c4_needed.txt"; else pass "检查4 核心 .so 无 GPLv2 动态依赖" "NEEDED 见 c4_needed.txt"; fi
  fi
else
  info "检查4 APK 许可证核查" "未找到 APK，跳过 APK 内容检查"
fi
# 第三方依赖声明
( cd "$REPO" && grep -rnE '^\s*(implementation|api|compileOnly|runtimeOnly)\b' --include='*.kts' --include='*.gradle' . 2>/dev/null | grep -v '^./.git/' ) > "$EVDIR/c4_gradle_deps.txt" || true
info "检查4 Gradle 依赖声明" "$(wc -l < "$EVDIR/c4_gradle_deps.txt") 条，见 c4_gradle_deps.txt（ARCH 1.1：运行时第三方库应为无）"

# ======================= 检查 5：漏洞与秘密 =======================
( cd "$REPO" && grep -rnEI '(password|passwd|secret|api[_-]?key|access[_-]?token|private[_-]?key|BEGIN [A-Z ]*PRIVATE KEY|AKIA[0-9A-Z]{16}|ghp_[A-Za-z0-9]{20,}|xox[baprs]-)' \
    --exclude-dir=.git --exclude-dir=build --exclude-dir=.gradle . 2>/dev/null | grep -viE 'PHASE1_PRD|SKILL.md|references/' ) > "$EVDIR/c5_secrets.txt" || true
( cd "$REPO" && find . -path ./.git -prune -o -type f \( -name '*.keystore' -o -name '*.jks' -o -name '*.pem' -o -name '*.key' -o -name '.env' -o -name 'local.properties' \) -print ) > "$EVDIR/c5_secret_files.txt" || true
if [[ -s "$EVDIR/c5_secret_files.txt" ]]; then fail "检查5 无密钥/口令文件入库" "见 c5_secret_files.txt"
else pass "检查5 无密钥/口令文件入库" "0 个"; fi
if [[ -s "$EVDIR/c5_secrets.txt" ]]; then review "检查5 无硬编码秘密" "$(wc -l < "$EVDIR/c5_secrets.txt") 处关键字命中，见 c5_secrets.txt，需人工排除误报"
else pass "检查5 无硬编码秘密" "0 处"; fi

# 不安全 C 调用
( cd "$REPO" && grep -rnE '\b(strcpy|strcat|sprintf|vsprintf|gets|scanf|tmpnam|mktemp)\s*\(' native --include='*.c' --include='*.h' 2>/dev/null ) > "$EVDIR/c5_unsafe_c.txt" || true
if [[ -s "$EVDIR/c5_unsafe_c.txt" ]]; then review "检查5 无不安全 C 调用（strcpy/strcat/sprintf/gets 等）" "$(wc -l < "$EVDIR/c5_unsafe_c.txt") 处，见 c5_unsafe_c.txt，需人工确认边界"
else pass "检查5 无不安全 C 调用（strcpy/strcat/sprintf/gets 等）" "0 处"; fi
# 潜在命令注入 / 危险函数仅记录
( cd "$REPO" && grep -rnE '\b(system|popen)\s*\(' native app/src --include='*.c' --include='*.kt' 2>/dev/null ) > "$EVDIR/c5_system_popen.txt" || true
if [[ -s "$EVDIR/c5_system_popen.txt" ]]; then review "检查5 system/popen 调用" "$(wc -l < "$EVDIR/c5_system_popen.txt") 处，见 c5_system_popen.txt"
else pass "检查5 无 system/popen 调用" "0 处"; fi

# debuggable / allowBackup
MAN="$REPO/app/src/main/AndroidManifest.xml"
if [[ -f "$MAN" ]]; then
  cp "$MAN" "$EVDIR/c5_AndroidManifest.xml"
  if grep -qE 'android:allowBackup="true"' "$MAN"; then review "检查5 allowBackup" "Manifest 显式 allowBackup=true，建议关闭或说明"
  elif grep -qE 'android:allowBackup="false"' "$MAN"; then pass "检查5 allowBackup" "allowBackup=false"
  else review "检查5 allowBackup" "Manifest 未声明 allowBackup（默认 true），建议显式关闭"; fi
  if grep -qE 'android:debuggable="true"' "$MAN"; then review "检查5 debuggable" "Manifest 写死 debuggable=true"; else info "检查5 debuggable" "Manifest 未写死 debuggable"; fi
else
  block "检查5 Manifest 检查" "未找到 app/src/main/AndroidManifest.xml"
fi
# qa 验收包必须 debuggable=true（PRD 通用规则），release 包不应 debuggable
( cd "$REPO" && grep -rnE 'debuggable|isDebuggable' app/build.gradle.kts build.gradle.kts 2>/dev/null ) > "$EVDIR/c5_debuggable_gradle.txt" || true
info "检查5 Gradle debuggable 配置" "$(tr '\n' ';' < "$EVDIR/c5_debuggable_gradle.txt")（验收 qa 包需 debuggable=true 以支持 run-as；正式发布包应关闭）"
if [[ -n "$APK_PATH" ]] && command -v aapt2 >/dev/null 2>&1; then
  aapt2 dump xmltree --file AndroidManifest.xml "$APK_PATH" > "$EVDIR/c5_apk_manifest.txt" 2>&1 || true
  grep -nE 'debuggable|allowBackup' "$EVDIR/c5_apk_manifest.txt" >> "$EVDIR/c5_debuggable_gradle.txt" || true
fi
# exported 组件
if [[ -f "$MAN" ]]; then
  grep -nE 'android:exported="true"' "$MAN" > "$EVDIR/c5_exported.txt" || true
  info "检查5 exported=true 组件" "$(wc -l < "$EVDIR/c5_exported.txt") 处（Launcher Activity 正常），见 c5_exported.txt"
fi
finish_item
