# inv 0.6.9 安装包故障记录 — 2026-12-13

## 现象
`dist/inv-setup-0.6.9.exe` 23,333,054 B / sha256 C3D78A9A...41A6 / NotSigned。
`reports/acceptance-20261213-132128.log`：step1 WARN(未签名)、step2 FAIL `silent install :: exit=0 inv.exe present=False`，step3–10 全部 SKIP，`ACCEPTANCE_RESULT=FAIL`。

## 根因（已定位到文件级，未修复）
`installer/inv.nsi` 被按行批量删除：所有以 `Section` 开头的行为 4 行

- `1063 Section "$(INV_SEC_CORE)" SEC_CORE`
- `1178 Section "$(INV_SEC_PATH)" SEC_PATH`
- `1182 Section "$(INV_SEC_SHORTCUT)" SEC_SHORTCUT`
- `1228 Section "Uninstall"`

且 `Function .onInit`（第 1473 行）出现在第一个 Section 之前 —— 正常 NSIS 脚本不会如此排列。安装程序因此只剩 .onInit 的“静默分支 + 版本比较 Quit”，没有任何文件拷入的动作，静默安装 exit=0 即退出。
旁证：`inv.nsi.bak062` 仅 6 字节，`_nsi_part1..4b.tmp`/`_t.nsi` 是 2026-12-05 的旧分片，备份不可用。

## 探针结论（为何不能就地修）
对 inv.nsi 做级联裁剪（只留头 / 头+onInit / 头+到 Uninstall）三种变体，makensis 全部 exit=1，且产物只有 363–373 B；原样编译 exit=0 且能生成 23,333,054 B（时间戳 13:17 未变）。说明当前文件在结构上已不自洽，裁剪式二分无意义，必须整体恢复。

## 另附：.onInit 静默分支的关键逻辑

- 读取 HKLM `UNINST_KEY` / `UNINST_KEY32` / HKCU 的 DisplayVersion、InstallLocation、DataLocation、Scope
- 若 InstallLocation 下没有 `vanade.dll`，视为无存活副本，清空 $R4
- `${VersionCompare} $R6 ${VER_FULL} $3`，`$3 == 1`（已装更新）时 `SetErrorLevel 0` + `Quit`
- `!ifdef INV_FORCE_CURRENT_USER` 时强制 `SetShellVarContext current`，$INSTDIR=${DEFAULT_INSTDIR}、$R5=${DEFAULT_DATADIR}
- 注册表残留：HKCU Uninstall\Inv 仍记 0.6.9 / Scope=0 / DataLocation 值为字面量 `$COMMONAPPDATA\Infinity\inv`（未展开），待核

## 待办（下次接手直接做）

1. 恢复 inv.nsi 的 Section 区（SEC_CORE 到 SectionEnd 1175、SEC_PATH、SEC_SHORTCUT、Uninstall 段），再 `build.ps1` 重出 setup。
2. 重跑 `tools/acceptance.ps1` 直到 step2/3/7 通过；验收判据是 `inv.exe` 与 `vanade.dll` 双双落盘，不看 exit code。
3. 未签名问题：step1 需改签名或显式标注为 WARN-only 门禁。
4. 清理工作树残留：`%SystemDrive%/`（被错误展开的目录）、`installer/_nsi_part*.tmp`、`_t.nsi`、`probe_hdr.nsh`、`shell/src/shell_a.txt`、`shell/src/util.rs`、`r7/`、`settings.json`。
5. CMakeLists/VERSION/schema/commands.json/shell 等 11 个改动文件仍未提交。

## 经验沉淀
见记忆库 mem-mxlf9ru9-uot2o5（批量拦截器截断 .nsi 的判别）与 mem-mxlf9rvo-cglept（inv 静默安装 .onInit 逻辑与判据）。