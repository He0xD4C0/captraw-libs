# ART 直接导入来源与许可证记录

> 状态：2026-12-20。本文对应“直接把固定版 ART 源码取下来，大幅精简、改写、重构进 `core/`/`lib/`”的路线，见 [ARCHITECTURE](ARCHITECTURE.md) 与 [REPO-SPLIT](REPO-SPLIT.md) 的路线纠正。**不是给 ART 打补丁**：新功能不新增或维护 `native/patches/patch-*.mjs`、compat 层或上游 patch 流水线。

逐文件的元数据清单是 [docs/ART-IMPORTS.json](ART-IMPORTS.json)，只记录来源、哈希、本地落点与改动摘要，不嵌入任何源码或二进制。校验器是 [scripts/art-imports.mjs](../scripts/art-imports.mjs)，单元测试是 [tests/unit/art-imports.test.mjs](../tests/unit/art-imports.test.mjs)。

## 固定上游

| 项目 | 值 |
|---|---|
| 项目 | ART |
| 仓库 | <https://github.com/artraweditor/ART> |
| commit | `1e0e12c62e4f329d30bb5624d62a23a663ffbe6b` |
| 源码归档 | <https://codeload.github.com/artraweditor/ART/tar.gz/1e0e12c62e4f329d30bb5624d62a23a663ffbe6b> |
| 归档 SHA-256 | `cee0ccf71e10e13c195e7ab3fb426564ba051bbaaa39ad43e6ed4d0e997a1855` |
| 上游许可证 | `GPL-3.0-or-later` |

清单的 `upstream` 块必须逐字段等于上表（`project`、`repository`、`commit`、`tarballSha256`、`license`）；每条 import 的 `upstreamCommit` 也必须等于这个固定 commit。校验器不联网、不下载或解包归档。

## 直接导入规则

1. **只从固定上游取源码**：下载并核对上表归档 SHA-256 后解压，读取需要的上游文件；不要改动或重新 packing 上游树。任何并非来自该固定 commit 的代码不得登记为 ART import。
2. **大幅改写而非打补丁**：把所需算法/数据结构直接导入 `core/` 或 `lib/`，按 Core/Libs 边界重构为自有实现。去掉不需要的 `src/gui/*`、GTK/GTKmm/Cairo/glibmm 类型、全局设置、日志/缓存、文件 I/O、渲染代码与运行时 patch 依赖；改成显式输入、可测试的接口和自有命名。不要复制上游目录结构、`art::gui` 或 compat 类型作为长期方案。
3. **保留版权、许可证与来源头**：来自 ART 的源码保留原版权声明和 GPL 声明，并加上 CaptRAW 版权与 SPDX。源码头部的首个 16 KiB 内必须有 ART 来源标记（规范写法 `Adapted from ART`）与固定 commit。推荐格式：

   ```cpp
   // SPDX-License-Identifier: GPL-3.0-or-later
   // Copyright (c) <upstream year> <upstream authors>
   // Copyright (C) 2026 CaptRAW Contributors
   //
   // Adapted from ART (artraweditor/ART) <upstream path> at commit 1e0e12c62e4f329d30bb5624d62a23a663ffbe6b.
   // Summary: <what was kept and what was removed/rewritten>.
   ```

   校验器接受同一含义的 `Adapted from ART`、`Derived from ART`、`Ported from ART`、`Based on ART`，并要求同一文件头出现完整 commit。未保留原版权/许可证文本或缺少来源头会被拒绝。自有新增的测试/适配代码若不含上游源码，使用 CaptRAW 自己的版权与 SPDX 头，不要伪称 `Adapted from ART`。
4. **许可证合规**：ART 源码按 `GPL-3.0-or-later` 分发；导入文件的 `license` 字段写实际 SPDX 表达式（当前切片为 `GPL-3.0-or-later`）。发布包保留 `LICENSE`、`COPYRIGHT`、`AUTHORS`、[THIRD_PARTY](../THIRD_PARTY.md) 及上游 `LICENSE.txt` 的声明要求；不把上游代码改标为 MIT/BSD/CC0，不引入与 GPL 义务冲突的闭源运行库。DCP 用户数据、Adobe 资产与随包源码分开处理。
5. **逐文件可追溯**：每个实际被导入并改写的本地源码文件必须在某条记录的 `localPaths` 中恰好出现一次；每个被参考/改编的上游文件必须在同条记录的 `upstreamPaths` 中给出规范相对路径与固定上游字节的 SHA-256。新增切片应追加新的 import 记录（新 `id`、日期、摘要），不要改写旧记录假装没有变化；若同一本地文件继续演化，保留其原始上游来源记录并在 `adaptation` 中补充后续改写说明。

> 旧文件 `scripts/art-provenance.mjs`（`generate`/`verify`，上游树 vs 补丁树的 changed/added/removed 清单）只服务旧 native 的 ART 补丁路线与历史归档，**已过时，不作为新导入的判据**。新导入以 [ART-IMPORTS.json](ART-IMPORTS.json) + `scripts/art-imports.mjs validate` 为准。

## Manifest 结构

`docs/ART-IMPORTS.json` 为 UTF-8 JSON，`schemaVersion` 当前为 `1`，只允许以下字段（任意层级出现未知字段都会被拒绝）：

```json
{
  "schemaVersion": 1,
  "upstream": {
    "project": "ART",
    "repository": "https://github.com/artraweditor/ART",
    "commit": "1e0e12c62e4f329d30bb5624d62a23a663ffbe6b",
    "tarballSha256": "cee0ccf71e10e13c195e7ab3fb426564ba051bbaaa39ad43e6ed4d0e997a1855",
    "license": "GPL-3.0-or-later"
  },
  "imports": [
    {
      "id": "dcp-metadata",
      "date": "2026-12-20",
      "license": "GPL-3.0-or-later",
      "upstreamCommit": "1e0e12c62e4f329d30bb5624d62a23a663ffbe6b",
      "localPaths": ["lib/include/captraw/dcp_metadata.hpp", "lib/src/dcp_metadata.cpp"],
      "upstreamPaths": [
        {"path": "src/engine/dcp.cc", "sha256": "<上游文件字节的 64 位小写 SHA-256>"},
        {"path": "src/engine/dcp.h", "sha256": "<上游文件字节的 64 位小写 SHA-256>"}
      ],
      "adaptation": "简短单行说明：保留什么、改写/删除了什么、行为变化。"
    }
  ]
}
```

字段约束：

- `schemaVersion` 必须为 `1`；`imports` 为非空数组。
- 每条 import：`id` 为唯一的非空小写标识符（字母、数字、`.`、`_`、`-`，如 `dcp-metadata`）；`date` 为真实存在的日历日期 `YYYY-MM-DD`；`license` 为非空 SPDX 表达式（不加首尾空白）；`upstreamCommit` 等于固定 commit；`adaptation` 为非空单行摘要（无控制字符）。
- `localPaths` 非空，元素为规范化的仓库相对 POSIX 路径（`/` 分隔，无盘符、开头 `/`、反斜杠、空段、`.`、`..` 或控制字符）；同一 import 内和整个清单内均不得重复。
- `upstreamPaths` 非空，每项只含 `path`（同上相对 POSIX 路径规则）与 `sha256`（64 位小写十六进制，必须是固定 ART 归档内该路径文件的原始字节摘要）；同一 import 内路径不得重复，`path` 相对上游解压根定位，如 `src/engine/dcp.cc`。不同 import 可以引用同一上游文件（不同重构切片），但各自都要写明摘要。
- 本地源码文件（扩展名 `.c/.cc/.cpp/.cxx/.h/.hh/.hpp/.hxx/.inl/.ipp/.m/.mm/.ts/.tsx/.mts/.cts/.js/.jsx/.mjs/.cjs/.py/.rs/.swift/.java/.kt`）在仓库根下的首个 16 KiB 必须含来源短语与固定 commit；非源码文件（文档、`.json`、`.txt`、资源等）只需要存在且为普通文件。校验器拒绝符号链接/非普通文件路径。

### 当前登记：DCP metadata 直接导入切片

`id: "dcp-metadata"`（2026-12-20，`GPL-3.0-or-later`）：

本地改写文件（`localPaths`）：

- `lib/include/captraw/dcp_metadata.hpp`
- `lib/src/dcp_metadata.cpp`

上游来源文件（`upstreamPaths`，摘要为固定 ART 归档内原始字节的 SHA-256）：

| 上游路径 | SHA-256 |
|---|---|
| `src/engine/dcp.cc` | `163a5fe6d70fec543637e7c9c66d1b9507f653a87fc8ed4a11c5f29b76c7806f` |
| `src/engine/dcp.h` | `2e7a260c97ea281a6accac462a6336c37037a021abe048ee6dc60bd19dd3ae33` |

改动摘要（完整文本见 JSON 的 `adaptation`）：把 ART 的 DCP metadata 解析器与 `DCPProfile` 构造中的 metadata 读取逻辑改写为独立的 C++17 头文件/源文件对；用带边界/类型/计数/重复/越界/有限性检查的内存 TIFF 字节流解析替换 `FILE*`；以标准库替换 Glib/ART 类型；移除了渲染/apply、dcamprof 色相插值、`DCPStore`/缓存、ART 设置/日志和嵌入的 Adobe Camera Raw 默认 tone curve，仅把 `calibrationIlluminantToTemperature()` 保留为 `illuminantTemperature()`。上游属性结构保留在 GPL 源码中，完整原版权头（Oliver Duis / RawTherapee）与 GPL 声明保留在两个本地文件头部。

该切片随附的 `lib/tests/dcp_metadata_smoke.cpp` 是 CaptRAW 自写的测试代码（自己保留 SPDX 与 CaptRAW 版权，没有复制上游源码），因此**不列入** `localPaths`；若以后复用上游测试源码或数据，应为它单独写来源头并按上面的规则加入清单。后续 DNG 嵌入提取、色彩曲线/算子等切片沿用同一格式追加记录。

## 下载、核对与复核

下载并校验固定归档（脚本本身不执行这些动作）：

```sh
curl -fL --retry 3 -o art.tar.gz \
  https://codeload.github.com/artraweditor/ART/tar.gz/1e0e12c62e4f329d30bb5624d62a23a663ffbe6b
sha256sum art.tar.gz
# 期望：cee0ccf71e10e13c195e7ab3fb426564ba051bbaaa39ad43e6ed4d0e997a1855  art.tar.gz
mkdir -p art-r4 && tar -xzf art.tar.gz -C art-r4
# 解压根：art-r4/ART-1e0e12c62e4f329d30bb5624d62a23a663ffbe6b
```

Windows 可用 `Get-FileHash -Algorithm SHA256 .\art.tar.gz` 核对同一摘要。回填清单时，对每个上游文件用 `sha256sum <解压根>/<path>`（或 `Get-FileHash`）计算其准确字节的 SHA-256，再写入 `upstreamPaths`。

## 运行校验

```sh
# 默认读取 docs/ART-IMPORTS.json，仓库根为本仓库（只读、无需归档）：
node scripts/art-imports.mjs validate

# 同时核对已解压固定 ART 根内所有列出的上游文件 SHA-256：
node scripts/art-imports.mjs validate --upstream-root /path/to/ART-1e0e12c62e4f329d30bb5624d62a23a663ffbe6b

# 机器可读输出、显式指定 manifest/repo root：
node scripts/art-imports.mjs validate --manifest docs/ART-IMPORTS.json --root . --upstream-root <解压根> --json
```

- `--manifest <file>` 默认 `docs/ART-IMPORTS.json`（按脚本所在仓库根定位）；`--root <dir>` 默认仓库根（`localPaths` 相对它解析）；`--upstream-root <dir>` 可选（题述解压的固定 ART 根），传入后会核对每个 `upstreamPaths` 文件。命令行相对路径按当前工作目录解析。
- `validate` 只读，不写清单、不修改上游树、不联网、不下载。校验项：
  1. 清单 JSON 可解析、schema 与未知字段、固定 `upstream` pin、import 字段/路径/摘要/日期/唯一性；
  2. `--root` 为真实目录；每个 `localPaths` 存在、为普通文件（拒绝符号链接/目录），源码文件头部含来源短语与固定 commit；缺失或全部错误会一并报告；
  3. 若给出 `--upstream-root`：该根存在且为目录，每个上游路径逐段检查并在不跟随符号链接的前提下定位普通文件，流式 SHA-256 与清单比对；缺失、符号链接、非普通文件或摘要不符都会逐项报告。
- 退出码：`0` 校验通过；`1` 校验失败/IO 错误（错误写到 stderr，`--json` 时完整报告 JSON 写到 stdout 且 stderr 为空）；`2` 用法错误（stderr 附 `Usage:`）。`--help`/`-h` 输出用法并退出 `0`。
- `--json` 输出字段：`ok`、`manifest`、`root`、`upstreamRoot`、`schemaVersion`、`imports`、`localFiles`、`upstreamFiles`、`upstreamChecked`、`errors[]`。`upstreamChecked` 仅在提供有效 `--upstream-root` 并执行核对后为 `true`。
- 不带 `--upstream-root` 时仍检查清单结构、固定 pin、本地文件与来源头；只是不计算上游文件摘要。没有归档的 CI 可先跑这一层；能取得固定归档的 CI/发布检查应加 `--upstream-root` 完成哈希核对。`.github/workflows/lib-kernel.yml` 的 `provenance` job 即无归档结构层（Round82 加，Actions 远端未运行）。Node 调用方可直接 `import {validateManifest, auditImports, validateImports, UPSTREAM, DEFAULT_MANIFEST_PATH, REPO_ROOT} from './scripts/art-imports.mjs'`（`validateImports` 失败时抛出带 `.report` 的 Error）。

### 2026-12-20 追加：`saturation-vibrance`

`id: "saturation-vibrance"`（`GPL-3.0-or-later`）：本地源码
`lib/include/captraw/saturation.hpp`、`lib/src/saturation.cpp`；上游来源
`src/engine/color.h`（SHA `434a1d63a9ced3aae1700a08f9545d642ded6bcc94f606c9e1bfda55bdb7db76`）与
`src/engine/ipsaturation.cc`（SHA `01b325ae59d0f1ecc8fe9d85f899666faf158fd75304593fd116bb7cf11337a1`）。
改写为 `captraw::sat::apply`：保留 ART 工作空间亮度矩阵行、0..65535 float RGB 标度、
色差、`vibrance` 因子 `1-v/1000` 与噪声阈值 `2^-16` 上的 `sign*|d/65535|^v*65535`、
`saturation` 因子 `1+s/100`、最终噪声下界夹取及运算顺序；移除 ICCStore/Imagefloat/OpenMP/
ART params，以标准 `std::pow` 替代 `pow_F`（非 ART 位精确 oracle），显式有限性校验失败不改输出。
本地 CaptRAW 测试 `lib/tests/saturation_smoke.cpp`（47 checks）不列入 `localPaths`。
当前 manifest 为 **9 imports / 18 local / 35 upstream**，已用真实固定 ART 解压树核对全部上游 SHA（Round92 最终再次核对 35 文件，带真实树四测试 27/27 pass）。

## 新增直接导入切片

1. 下载并核对固定归档 SHA-256，解压到只读参考目录；确认只使用该 commit 的文件。
2. 在 `core/` 或 `lib/` 写入大幅精简/改写后的源码，保留原版权与 GPL 声明，加 SPDX 与包含 `Adapted from ART ... at commit 1e0e12c...` 的来源头（首 16 KiB 内）。
3. 计算每个上游来源文件的原始字节 SHA-256，并在 `docs/ART-IMPORTS.json` 的 `imports` 追加一条记录：新唯一 `id`、真实 `date`、`license`、固定 `upstreamCommit`、按字典序排列的 `localPaths`、`{path, sha256}` 的 `upstreamPaths`、单行 `adaptation` 摘要。
4. 运行 `node scripts/art-imports.mjs validate --upstream-root <解压根>` 与 `node --check scripts/art-imports.mjs`；跑 `node --test tests/unit/art-imports.test.mjs`。提交前用 `git diff`/审阅确认新增的 ART 派生文件都在清单内。

## 校验器的边界

- 校验器不会下载/解包归档，也不自行比较整个 tarball 的 SHA-256；它信任操作者/CI 按上文核验后提供的 `--upstream-root`。清单固定 pin 与提供根内文件摘要共同约束来源。若需要完全自动验证归档，可在 CI 下载步骤先核对 tarball 摘要再传 `--upstream-root`。
- 上游哈希只覆盖 `upstreamPaths` 中列出的文件；本地文件只检查存在性、普通文件类型和源码头部来源线索，**不冻结本地内容哈希**（本地实现会继续重构演化，哈希写入清单会制造噪声）。
- 校验器不会自动发现“忘了登记的新导入文件”或未列出的上游依赖；`localPaths` 全局唯一性只能防止同一文件被重复归属，覆盖仍靠代码审阅与 CI 的清单检查。
- 来源头检查读取 UTF-8 解码后的前 16 KiB：标记或 commit 被放到 16 KiB 之后会失败；非源码文件不检查注释头。
- 当前测试只在 Windows Node v26.13.1 实际运行；`--upstream-root` 的真实 ART 归档核对仅在解压树可用时执行（测试会检测环境变量 `CAPTRAW_ART_UPSTREAM_ROOT` 或约定临时路径，否则该项 skip），不依赖网络。
