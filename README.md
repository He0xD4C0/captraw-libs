<!-- SPDX-License-Identifier: GPL-3.0-or-later -->
<!-- Copyright (C) 2026 CaptRAW Contributors -->

# captraw-libs 内核候选骨架（`lib/`）

> 状态：2026-12-20 候选。本轮在 Windows x64 上以 MSVC 14.44 与 Clang-cl 23.1.7 静态
> Release 构建，并在 WSL2 Ubuntu x86_64（GCC 15.2.0、CMake 4.2.3、Ninja 1.13.2）以
> `BUILD_SHARED_LIBS=OFF` 与 `ON` 单 job 构建，均 **18/18 CTest 通过、0 failures、0 warnings**：
> kernel 292、module loader 91、exposure 1929、tonecurve 2357、whitebalance 2721、DCP metadata
> 纯合成 2437（含大小端合成 DNG IFD0 嵌入 DCP 标签）、DCP tables 10,438、DCP color 932、
> ColorTemp 54,080、DCP apply 1220、softlight 169、softlight 模块 125、channel mixer 218、
> channel mixer 模块 265、operator family 106、blackwhite 197、saturation 47、saturation 模块 92；默认合成合计 **77,716 checks**。本轮未重跑真实 160 DCP 扫描
> （前轮带扫描 77,629，叠加 218、265、87 与 197 的算术值 78,199 非本轮实测）；MSVC 共享配置已复测 **18/18、0 warnings**。
> 仍未验证 macOS、Linux 桌面/打包或 Linux GPU；详见 [LINUX-VERIFICATION](../docs/LINUX-VERIFICATION.md)。
> 本目录规划为未来 `captraw-libs` 仓库的根；它目前只是
> CaptRAW 仓库中的新目录，尚未接入 `native/`、Electron 或打包流程。DCP 元数据、DCP 查表、
> DCP 相机色彩矩阵、白平衡色温、prepared DCP apply/step2、soft-light、channel mixer、黑白混合与 saturation/vibrance 等九个切片直接取自固定 ART 源码
> 精简改写（见“ART 直接导入出处、许可证与改动摘要”与
> [docs/ART-IMPORTS.json](../docs/ART-IMPORTS.json)），其余内核/曝光/色调曲线/白平衡模块与
> softlight/chmixer 模块适配层代码为 CaptRAW 自写；soft-light 注册为第四个可加载模块
> `captraw.softlight`，channel mixer 注册为第五个 `captraw.chmixer`。色调曲线模块链接并使用上述 ART 派生的 `captraw_dcp_tables` 数学，白平衡模块
> 链接并使用上述 ART 派生的 `captraw_colortemp` 数学（见后文）。

## 定位

- 单内核（CMake 目标 `captraw_kernel`，别名 `captraw::kernel`），只做纯计算：
  缓冲区视图、ROI/halo 映射、算子描述符、串行 CPU 执行、稳定缓存键序列化、
  按显式路径按需加载模块并校验其 ABI/身份。
- 不包含进程、IPC/JSON 协议、会话、作业调度、FrameLease、资源预算、缓存存储或
  持久化状态；这些属于 Core。库内没有全局可变状态，也不创建线程。
- **无第三方依赖**：只用 C++17 标准库及 POSIX `dlopen`/`dlsym`、Win32
  `LoadLibraryExW` 等平台动态加载 API；C ABI 公共头不包含平台库头或原生句柄类型，只使用
  固定宽度整数、枚举、POD/函数指针与不透明句柄，可按 C11 及以上或 C++ 语法包含。
  `captraw_kernel` 与曝光模块为 CaptRAW 自写，不含 ART 代码；`captraw_dcp_metadata`、
  `captraw_dcp_tables`、`captraw_dcp_color`、`captraw_colortemp` 与 `captraw_dcp_apply`
  是固定 ART 源码的精简改写（GPL-3.0-or-later），不链接 ART 运行时、Glib、LCMS 或
  `native/`，只依赖 C++17 标准库。色调曲线模块本身为 CaptRAW 自写的公共 ABI 模块，
  但链接并使用 `captraw_dcp_tables` 的 ART 派生数学，整体按 GPL-3.0-or-later 分发；
  白平衡模块同样为 CaptRAW 自写的公共 ABI 模块，链接并使用 `captraw_colortemp` 的
  ART 派生数学，整体按 GPL-3.0-or-later 分发。
- CPU 路径是演示和未来规范参考的起点。目前没有 Vulkan 实现、解码/完整色彩管线；除
  曝光增益、色调曲线（复用 `captraw_dcp_tables` 的 `AdobeToneCurve`）与白平衡（复用
  `captraw_colortemp` 的 `ColorTemp`）外，没有其它注册进
  内核 ABI 的 DCP 算子（相机矩阵、HueSat/LookTable 与 prepared
  apply 仍只是静态库，不随动态模块导出）；动态模块加载只覆盖下文范围，没有制品校验、
  依赖解析、自动 provider 回退或全局模块注册表。

## 构建与测试（Windows MSVC 已验证）

在 CaptRAW 仓库根目录执行：

```sh
cmake -S lib -B build/kernel -DCMAKE_BUILD_TYPE=Release
cmake --build build/kernel --config Release
ctest --test-dir build/kernel -C Release --output-on-failure
```

仅运行曝光模块 smoke：

```sh
ctest --test-dir build/kernel -C Release -R captraw_exposure_module_smoke --output-on-failure
```

仅运行色调曲线模块 smoke（2357 checks，纯合成曲线参数与像素向量，不读外部文件）：

```sh
ctest --test-dir build/kernel -C Release -R captraw_tonecurve_module_smoke --output-on-failure
```

仅运行白平衡模块 smoke（2721 checks，纯合成温度/green/equal 参数与冻结像素向量，不读外部文件）：

```sh
ctest --test-dir build/kernel -C Release -R captraw_whitebalance_module_smoke --output-on-failure
```

仅运行 DCP 元数据 smoke（默认只用测试内生成的 TIFF/DCP/DNG IFD0 字节，不依赖样本目录）：

```sh
ctest --test-dir build/kernel -C Release -R captraw_dcp_metadata_smoke --output-on-failure
```

可选扫描真实 `data/dcpprofiles` 目录（不进默认 CTest；把示例路径替换为固定 ART 源码树中
的目录）：

```sh
build/kernel/captraw_dcp_metadata_smoke <path-to-dcpprofiles>
CAPTRAW_DCP_PROFILES_DIR=<path-to-dcpprofiles> build/kernel/captraw_dcp_metadata_smoke
```

扫描只处理该目录（非递归）下扩展名为 `.dcp`（不区分大小写）的普通文件；目录为空或不可读时
smoke 失败，每个解析失败的配置文件都会打印文件名、状态与诊断消息。

仅运行 DCP 查表/HSV/色调曲线/基线曝光 smoke（纯合成 `DcpMetadata`，不读文件、不需要
ART 源码树，10,438 checks）：

```sh
ctest --test-dir build/kernel -C Release -R captraw_dcp_tables_smoke --output-on-failure
```

仅运行 DCP 相机色彩矩阵 smoke（932 checks，纯合成 `DcpMetadata`）：

```sh
ctest --test-dir build/kernel -C Release -R captraw_dcp_color_smoke --output-on-failure
```

仅运行白平衡色温 smoke（54,080 checks）：

```sh
ctest --test-dir build/kernel -C Release -R captraw_colortemp_smoke --output-on-failure
```

仅运行 prepared DCP apply/step2 smoke（纯合成元数据，1220 checks；不读文件、不需要 ART
源码树）：

```sh
ctest --test-dir build/kernel -C Release -R captraw_dcp_apply_smoke --output-on-failure
```

可选对固定 ART 的 `data/dcpprofiles` 目录做 prepare/apply 健壮性 sanity（不进默认 CTest）：

```sh
build/kernel/captraw_dcp_apply_smoke <path-to-dcpprofiles>
CAPTRAW_DCP_PROFILES_DIR=<path-to-dcpprofiles> build/kernel/captraw_dcp_apply_smoke
```

它对每个可解析的 `.dcp` 以固定的合成白平衡/相机矩阵/ProPhoto 工作空间调用 `prepareDcpApply`
并对 5 个合成探针像素调用 `applyComplete`，只验证不崩溃、状态为 Ok、输出有限，不是 ART
像素 oracle。

拆成独立的 `captraw-libs` 仓库后，把 `-S lib` 改为 `-S .`。要求 CMake ≥ 3.20
与 C++17 编译器；不调用 `find_package`，不下载依赖。默认构建静态库；动态库可用
`-DBUILD_SHARED_LIBS=ON` 构建（公共头提供 Windows `dllexport`/`dllimport` 与
ELF/Mach-O 默认可见性宏）。示例模块 `captraw_module_demo` 与线性曝光模块
`captraw_exposure_module`、色调曲线模块 `captraw_tonecurve_module`、白平衡模块
`captraw_whitebalance_module` 始终作为 `SHARED` 目标构建（统一去掉前缀，输出 Windows
`.dll`、Linux `.so` 或 macOS `.dylib`；`captraw_tonecurve_module` 同时链接
`captraw_kernel` 与静态 `captraw_dcp_tables`，`captraw_whitebalance_module` 同时链接
`captraw_kernel` 与静态 `captraw_colortemp`）；
`captraw_dcp_metadata`、`captraw_dcp_tables`、
`captraw_dcp_color`、`captraw_colortemp`、`captraw_dcp_apply` 始终作为独立的 `STATIC`
目标构建（`captraw_dcp_tables` 与 `captraw_dcp_color` 各自 PUBLIC 链接
`captraw_dcp_metadata`，`captraw_colortemp` 无模块依赖，`captraw_dcp_apply` PUBLIC 链接
`captraw_dcp_tables` 与 `captraw_dcp_color`；别名分别为 `captraw::dcp_metadata`、
`captraw::dcp_tables`、`captraw::dcp_color`、`captraw::colortemp`、`captraw::dcp_apply`），
不随 `BUILD_SHARED_LIBS` 改变；
内核在 POSIX 上按 `${CMAKE_DL_LIBS}` 链接系统动态加载库。测试由 `BUILD_TESTING`
（`include(CTest)`，默认开）控制，注册为 CTest `captraw_kernel_smoke`、
`captraw_module_loader_smoke`、`captraw_exposure_module_smoke`、
`captraw_tonecurve_module_smoke`、`captraw_whitebalance_module_smoke`、
`captraw_dcp_metadata_smoke`、`captraw_dcp_tables_smoke`、`captraw_dcp_color_smoke`、
`captraw_colortemp_smoke` 与 `captraw_dcp_apply_smoke`；loader smoke 由
CTest 用 `$<TARGET_FILE:...>` 和源码文件路径作为命令行参数获得示例/夹具模块位置，
曝光 smoke 用 `$<TARGET_FILE:captraw_exposure_module>`、色调曲线 smoke 用
`$<TARGET_FILE:captraw_tonecurve_module>`、白平衡 smoke 用
`$<TARGET_FILE:captraw_whitebalance_module>` 获得实际模块路径。构建目录
`build/kernel` 不属于交付物。

`--config Release` 与 `-C Release` 是多配置生成器（如 Visual Studio）指定配置所需
的写法；Ninja 等单配置生成器也接受这些选项。仓库另有
`.github/workflows/lib-kernel.yml`（Windows/Ubuntu × `BUILD_SHARED_LIBS=OFF/ON`
矩阵），但该 workflow **尚未在 GitHub Actions Runner 实际运行**，因此不把它算作
CI 结果；本机验证为 Windows MSVC + Ninja（静态与共享）以及 WSL2 Ubuntu GCC 15.2.0
Release 静态与共享单 job。Linux 验证只覆盖库级 CTest，不覆盖桌面/打包/GPU。

2026-12-20 本轮在 `%TEMP%` 独立目录实际配置、构建并运行 CTest：Windows MSVC 14.44
与 Clang-cl 23.1.7 静态 Release 各 **18/18**、`/W4 /permissive-`/Clang 0 warnings；
WSL2 Ubuntu GCC 15.2.0 的 `BUILD_SHARED_LIBS=OFF` 与 `ON` 各 **18/18**、0 warnings。
测试计数为 kernel 292、loader 91、exposure 1929、tonecurve 2357、whitebalance 2721、
DCP metadata 2437、DCP tables 10438、DCP color 932、ColorTemp 54080、DCP apply 1220、
softlight 169、softlight 模块 125、channel mixer 218、channel mixer 模块 265、
operator family 106、blackwhite 197、saturation 47、saturation 模块 92，默认合成合计 **77,716 checks / 0 failures**。
MSVC 共享配置已复测 **18/18、0 warnings**；真实 160 DCP 扫描本轮未重跑（前轮带扫描合计
77,629；叠加 218、265、87 与 197 的 78,199 仅为算术值，不是本轮实测）。验证后已清理全部临时构建目录。
完成情况见文末“验证状态”。

库实现与测试无条件使用 `try`/`catch`/`throw`，**要求开启 C++ 异常**（MSVC `/EHsc`
或等效；CMake 未加 `-fno-exceptions`，不支持关闭异常的构建配置）。

## 文件

| 路径 | 作用 |
|---|---|
| `CMakeLists.txt` | C++17 库目标（含 DCP 元数据、查表、相机色彩矩阵、ColorTemp、softlight、channel mixer、prepared DCP apply、black-white mixer 八个静态库）、共享库宏、示例模块、曝光/色调曲线/白平衡/softlight/chmixer/saturation 六个可加载模块、Vulkan 能力探针、条件构建 Vulkan 曝光 compute pilot、测试夹具、smoke 测试与 CTest 注册 |
| `include/captraw/kernel.h` | 公共 ABI 总头，仅聚合下列头 |
| `include/captraw/abi.h` | ABI 版本常量/查询、状态码、状态文本、导出/`noexcept` 宏 |
| `include/captraw/allocator.h` | 宿主分配器回调与有效性检查 |
| `include/captraw/buffer.h` | 像素格式、`BufferView`、`Rect`、`Halo`、校验、分配释放、ROI 映射 |
| `include/captraw/cancel.h` | 取消令牌回调与 NULL 安全查询 |
| `include/captraw/module.h` | 后端枚举、模块 manifest 与静态校验 |
| `include/captraw/module_loader.h` | 模块入口/描述符约定、不透明句柄、显式路径加载、校验与卸载 API |
| `include/captraw/operator.h` | 算子描述符、输入 ROI/halo 映射回调、执行回调、映射包装 |
| `include/captraw/executor.h` | 串行执行选项与入口 |
| `include/captraw/cache_key.h` | 参数指纹与缓存键大小/规范序列化 |
| `include/captraw/builtin.h` | 演示算子 `captraw.brightness` |
| `src/abi.cpp` | 版本查询与状态文本 |
| `src/allocator.cpp` | 分配器表检查 |
| `src/buffer.cpp` | Buffer 校验、宿主分配器分配/释放、矩形与 ROI/halo 求交 |
| `src/module.cpp` | manifest 校验（含 ABI 主/次版本检查） |
| `src/module_loader.cpp` | POSIX/Windows 显式路径加载、入口解析、ABI/身份/算子校验、失败卸库与卸载 |
| `src/operator.cpp` | 描述符校验与映射回调结果核验 |
| `src/builtin_brightness.cpp` | 最小 CPU 演示算子：RGB32F 线性增益/恒等 |
| `src/cache_key.cpp` | FNV-1a 参数指纹、稳定小端缓存键序列化 |
| `src/executor.cpp` | 取消令牌与串行 CPU 执行器 |
| `src/internal.hpp` | 实现私有校验辅助，不属于公共 ABI |
| `include/captraw/dcp_metadata.hpp` | 仅 C++17 的 DCP 元数据 API（`captraw::dcp`）；不并入 C ABI 总头 |
| `src/dcp_metadata.cpp` | 改编自 ART `src/engine/dcp.cc`/`dcp.h` 的纯内存 DCP TIFF/IFD0 解析与严格校验（同一入口也可读 DNG IFD0 中的 DCP 标签；不解析 DNG 容器） |
| `include/captraw/dcp_tables.hpp` | 仅 C++17 的纯 CPU DCP HSV/查表/Adobe tone curve/基线曝光 API（`captraw::dcp`）；不并入 C ABI 总头 |
| `src/dcp_tables.cpp` | 改编自 ART `dcp.cc`/`color.h`/`curves.h`/`diagonalcurves.cc` 等（固定 commit）的 2.5D/3D HSD 查表、`makeHueSatMap`、sRGB gamma 表与 Adobe 色调曲线/基线曝光应用 |
| `include/captraw/dcp_color.hpp` | 仅 C++17 的 DCP 相机色彩矩阵/白平衡到 XYZ 矩阵 API（`captraw::dcp`）；不并入 C ABI 总头 |
| `src/dcp_color.cpp` | 改编自 ART `dcp.cc`/`dcp.h`/`iccmatrices.h`/`rawimagesource.cc` 的矩阵、白平衡 neutral、`findXyztoCamera`/`neutralToXy`/`makeXyzCam` 实现（以状态码报告安全差异） |
| `include/captraw/colortemp.hpp` | 仅 C++17 的 `captraw::color::ColorTemp` 温度/green/equal 到 RGB 乘子与逆搜索 API；不并入 C ABI 总头 |
| `src/colortemp.cpp` | 改编自 ART `colortemp.h`/`colortemp.cc` 与 `iccmatrices.h` 的 `sRGBd65_xyz` 的白平衡色温模型 |
| `include/captraw/dcp_apply.hpp` | 仅 C++17 的 prepared DCP profile（`DcpPreparedProfile`）与相机 RGB→工作空间 apply / step2 像素 API（`captraw::dcp`）；不并入 C ABI 总头 |
| `src/dcp_apply.cpp` | 改编自 ART `dcp.cc`/`dcp.h` 的 `DCPProfile::apply`/`setStep2ApplyState`/`step2ApplyTile` 拼装与 `iccstore.cc` 的工作空间矩阵语义；单像素/单线程 tile 应用 |
| `include/captraw/softlight.hpp` | 仅 C++17 的 `captraw::softlight::applyRgb` 与可复用 `SoftLightCurve(strength)`（ART soft-light/Pegtop 混合 + sRGB gamma LUT，0..65535 域 RGB float；不含分配/写入错误状态）；不并入 C ABI 总头 |
| `src/softlight.cpp` | 改编自 ART `ipsoftlight.cc`/`color.h`/`color.cc`/`LUT.h`/`rt_math.h`：gamma2/igamma2、65536 LUT、float32 插值与 clip 语义，保持 0..65535 域与非 HDR 原值规则 |
| `modules/exposure/exposure_module.cpp` | 首个可加载算子模块：导出 v1 入口并注册 CPU 算子 `captraw.exposure`（线性曝光增益 `2**ev`） |
| `modules/tonecurve/tonecurve_module.cpp` | 第二个可加载算子模块：导出 v1 入口并注册 CPU 算子 `captraw.tonecurve`（ART 派生 `AdobeToneCurve`，0..65535 标度 RGB 色调曲线；链接静态 `captraw_dcp_tables`） |
| `modules/whitebalance/whitebalance_module.cpp` | 第三个可加载算子模块：导出 v1 入口并注册 CPU 算子 `captraw.whitebalance`（ART 派生 `ColorTemp` 温度/green/equal→RGB 乘子；链接静态 `captraw_colortemp`） |
| `modules/softlight/softlight_module.cpp` | 第四个可加载算子模块：导出 v1 入口并注册 CPU 算子 `captraw.softlight`（4 字节小端 float strength 0..100 或空参数恒等；链接静态 `captraw_softlight`，每次 execute 预建曲线，支持 ROI/步幅/原位/逐行取消） |
| `tests/kernel_smoke.cpp` | 无 gtest 的独立 `main`：正常、错误、取消、边界与键布局 |
| `tests/module_demo.cpp` | 示例 SHARED 模块：导出 v1 入口并注册 CPU 算子 `captraw.example.double` |
| `tests/module_loader_smoke.cpp` | 无 gtest 的独立 `main`：加载/校验/执行/失败/重复卸载 smoke 测试 |
| `tests/exposure_module_smoke.cpp` | 无 gtest 的独立 `main`：实际加载曝光 DSO，校验 descriptor、ROI/步幅、多 EV 数学、坏参数/view、取消与重载 |
| `tests/tonecurve_module_smoke.cpp` | 无 gtest 的独立 `main`：实际加载色调曲线 DSO，校验 descriptor、二进制参数/恒等捷径、冻结曲线向量、ROI/步幅/重叠、坏参数/view、取消与重载（2357 checks） |
| `tests/whitebalance_module_smoke.cpp` | 无 gtest 的独立 `main`：实际加载白平衡 DSO，校验 descriptor、36 字节二进制参数/恒等、冻结 RGB 乘子像素向量、clamp 委托、ROI/步幅/重叠、坏参数/view、取消与重载（2721 checks） |
| `tests/dcp_metadata_smoke.cpp` | 无 gtest 的独立 `main`：自生成 TIFF/DCP（大小端、inline/offset、全部字段、未知标签、畸形/截断输入）、合成大小端 DNG IFD0 嵌入 DCP 标签（非 DCP DNG 标签/大 count/越界值跳过、缺 DCP 标签、截断与畸形 DCP 标签拒绝）与可选真实目录扫描 |
| `tests/dcp_tables_smoke.cpp` | 无 gtest 的独立 `main`：纯合成 HueSatMap/LookTable/曲线/基线曝光夹具，含手工/独立参考计算与畸形输入断言（CaptRAW 自写，非 ART 测试） |
| `tests/dcp_apply_smoke.cpp` | 无 gtest 的独立 `main`：纯合成 prepared profile 夹具（apply 快/慢路径、HueSat 负值跳过与 hue 回绕、step2 baseline/Look/Tone 裁剪顺序、工作空间往返与 ProPhoto 跳过、forward/preferred 选择、开关、错误状态、复用与 tile），可选真实 DCP 目录健壮性扫描（CaptRAW 自写，非 ART 测试） |
| `tests/dcp_color_smoke.cpp` | 无 gtest 的独立 `main`：矩阵/xy 辅助、neutral、`findXyztoCamera`/`neutralToXy`/`makeXyzCam`（双光源、forward-matrix、回退与状态错误）夹具的 932 checks（CaptRAW 自写，非 ART 测试） |
| `tests/colortemp_smoke.cpp` | 无 gtest 的独立 `main`：快照、分支阈值、clamp、乘子模式、相等、非法输入、极端有限值与往返搜索的 54,080 checks（CaptRAW 自写，非 ART 测试） |
| `tests/softlight_smoke.cpp` | 无 gtest 的独立 `main`：非法参数/identity、3 个强度 × 65536 输入独立参考位级对照、Python 独立公式冻结样本（容差 0.05）、分数 LUT 插值、保护区/HDR/NaN/±Inf 域边界；169 checks（CaptRAW 自写，非 ART 测试） |
| `tests/softlight_module_smoke.cpp` | 无 gtest 的独立 `main`：实际加载 softlight DSO，校验 descriptor/ROI 映射、空参数与 strength 0 位级恒等、绝对冻结样本、25/50/75/100 强度 × 带 padding 步幅 ROI 对照、原位、直接回调参数/格式/重叠/包含错误、入口/行间/执行后取消；125 checks（CaptRAW 自写，非 ART 测试） |
| `include/captraw/chmixer.hpp` | 仅 C++17 的 ART 通道混合矩阵/像素 API（`captraw::chmixer`）：RGB 矩阵与 primaries/chroma 两模式、显式 RGB→XYZ 工作空间矩阵、参数校验、冻结矩阵与像素测试；不并入 C ABI 总头 |
| `src/chmixer.cpp` | 改编自 ART `ipchmixer.cc`/`coord.h`/`coord.cc`/`linalgebra.h`/`rt_math.h` 的矩阵与像素实现（未改 RGB 混合器几何、D65 白点、逆矩阵阈值/回退和逐通道零下限） |
| `include/captraw/blackwhite.hpp` | 仅 C++17 的 ART 黑白混合器子集 API（`captraw::bw`）：11 个 mixer 预设、9 个彩色滤镜、RGB-Abs/ROYGCBPM-Abs kcorec、归一化权重与无 gamma/无色偏 RGB 混合；不并入 C ABI 总头 |
| `src/blackwhite.cpp` | 改编自 ART `ipbw.cc` 的 `computeBWMixerConstants` 与 float RGB 混合路径；保留逐句滤镜归一化运算顺序，移除 Imagefloat/OpenMP/SIMD/GUI、gamma LUT 与 colorCast 分支 |
| `tests/blackwhite_smoke.cpp` | 无 gtest 的独立 `main`：7 组独立 numpy float32 冻结 mixer/像素对照、非有限/越界输入不改输出、NaN/Inf 像素传播与非法常量拒绝；197 checks（CaptRAW 自写，非 ART 运行时测试） |
| `tests/chmixer_smoke.cpp` | 无 gtest 的独立 `main`：参数默认/上下界校验、RGB 矩阵/像素下限与 NaN、singular 回退、非有限输入拒绝、4 组 numpy float32 独立预计算冻结矩阵与像素输出；218 checks（CaptRAW 自写，非 ART 测试） |
| `modules/chmixer/chmixer_module.cpp` | 第五个可加载算子模块：导出 v1 入口并注册 CPU 算子 `captraw.chmixer`（空参数/40 字节 RGB 矩阵/64 字节 primaries 小端参数；链接静态 `captraw_chmixer`，ROI/步幅/原位/逐行取消，输出仍逐通道零下限） |
| `modules/saturation/saturation_module.cpp` | 第六个可加载算子模块：导出 v1 入口并注册 CPU 算子 `captraw.saturation`，链接静态 `captraw_saturation`。小端参数契约：0 字节位精确恒等（含非有限位）；8 字节为 `saturation,vibrance`（固定 sRGB 工作空间亮度行）；20 字节额外三系数亮度行。非空参数要求 ROI 像素全部 finite，否则写前拒绝；finite 预扫与写出均逐行轮询取消（预扫阶段可无写中止，写出阶段取消保留已写行）。ROI/步幅/重叠/原位/逐行取消同既有模块。 |
| `tests/saturation_module_smoke.cpp` | CaptRAW 自写模块 smoke：真实 `captraw_module_load` 加载 `captraw_saturation_module`、校验 descriptor/identity、空/8/20 字节参数、自定义亮度行、非法长度/非有限参数不写、非有限像素拒绝、空参数保留 NaN/Inf 位、padding/跨步、原位一致视图、预扫/写出行取消时点与错误格式；92 checks |
| `tests/chmixer_module_smoke.cpp` | 无 gtest 的独立 `main`：实际加载 chmixer DSO，校验 descriptor/ROI 映射、空参数裁剪/坏参数与非法尺寸/模式/系数/NaN 零写入、40/64 字节冻结绝对像素与带 padding 布局/原位、不同步幅与包含 ROI、直接校验/重叠拒绝、取消与重载；265 checks（CaptRAW 自写，非 ART 测试） |
| `tools/vulkan_caps_probe.cpp` | 无 SDK 头/无 loader 链接的 Vulkan 能力探针（`captraw_vulkan_caps_probe`）：动态加载 Vulkan 1.1 实例、枚举物理设备/队列/内存/类型，text 与 `--json` 输出，软件设备标记与 `--require-hardware`；不是 compute 后端或 GPU 性能实现 |
| `tools/vulkan_exposure.comp` | CaptRAW 自写 GLSL 450 compute shader：64×1×1 workgroup，storage buffer 逐 float 乘 push-constant factor（功能 pilot，非生产色彩管线） |
| `tools/vulkan_exposure_spv.hpp` | 由上述 shader 用 glslangValidator 16.2.0 离线编译生成的 SPIR-V 内嵌字（1220 字节 / 305 words，SHA-256 `f38eaf59…15bd`）；非上游代码 |
| `tools/vulkan_exposure_pilot.cpp` | 仅当检测到官方 `vulkan/vulkan.h` 时构建的 compute 功能 pilot：动态函数指针、设备选择（默认拒绝软件）、host-coherent SSBO、push constant、descriptor/pipeline/command buffer、HOST→COMPUTE→HOST barrier、fence/readback 与 4096 float CPU 对照；无硬件性能门槛声明 |
| `tools/dcp_attribution.cpp` | CaptRAW 自写 DCP 署名清单工具（`captraw_dcp_attribution`）：用 `captraw::dcp::parseDcpMetadata` 递归解析固定 ART 上游树的 `.dcp`，输出带文件 SHA-256、名称/机型/版权/嵌入策略的 JSON；不做像素渲染、不嵌入 DCP 数据 |
| `tests/operator_family_smoke.cpp` | 无 gtest 的独立 `main`：真实加载 exposure/chmixer/whitebalance/softlight/tonecurve 五个 DSO，经 C ABI 串联执行 4×3、stride14、ROI {1,1,2,2}；逐阶段对照独立 numpy float32 冻结像素（容差 0.01/0.01/0.01/0.05/0.25），检查哨兵/负通道裁剪/中链取消零写入；87 checks（CaptRAW 自写，非 ART 测试） |
| `tests/module_no_entry.cpp` | 测试夹具 DSO：有效共享库但不导出查询入口 |
| `tests/module_bad_abi.cpp` | 测试夹具 DSO：导出查询入口但声明不兼容的 ABI major |

## 公共 ABI

- 版本为候选 **ABI 1.0.0**（`CAPTRAW_KERNEL_ABI_MAJOR/MINOR/PATCH`）。
  `captraw_abi_version_query` 在 NULL 输出时返回 `CAPTRAW_ERR_INVALID_ARGUMENT`；
  `captraw_status_message` 对任意枚举值都返回非 NULL 静态字符串。
- 所有导出函数由 `extern "C"` 声明、编译为 `noexcept`，参数/返回只使用固定宽度
  整数、枚举、POD 结构与函数指针；不暴露 `std::string`、模板、引用或异常。
  实现内调用回调时捕获异常：算子 ROI 映射或执行回调异常映射为
  `CAPTRAW_ERR_INTERNAL`，取消回调异常按已取消处理，分配器回调异常返回
  `CAPTRAW_ERR_INTERNAL`。回调自身仍应遵循 C ABI 不抛异常。
- 结构体按值布局属于 ABI；当前没有 `struct_size` 字段，任何布局变化都需提升
  ABI 主版本。头文件可被 C11+ 与 C++17 包含，但本轮只编译 C++17 库。ABI 假定
  `captraw_status`、`captraw_pixel_format`、`captraw_backend` 均为 32 位枚举，
  公共头在各枚举定义处用 C11 `_Static_assert` / C++17 `static_assert` 强制；
  `-fshort-enums` 等改变枚举宽度的选项会使其在包含头时编译失败，禁止用于 ABI 构建。
- **出参别名安全**：带输出的几何/映射/键/分配 API 先把输入读入局部值，完成校验与
  计算后才写回出参；失败路径也在读完输入后清零相应非 NULL 出参（各函数注释注明
  例外）。同类型合法别名调用受支持，例如
  `captraw_rect_intersect(&r, &b, &r)`、`captraw_rect_expand_halo(&r, &h, &r)`、
  `captraw_rect_clip_to_bounds(&r, w, h, &r)`、
  `captraw_roi_map_input(&r, &h, w, h, &r)`、
  `captraw_operator_map_input_roi(op, &roi, w, h, &halo, &roi)`、
  `captraw_params_hash(bytes, n, out_8bytes)`（`out_8bytes` 可指向字节序列内
  已正确对齐的任意可写 8 字节存储，或一个 `uint64_t` 对象；结果用 `memcpy`
  写回，不要求其中已存在 `uint64_t` 对象）、
  `captraw_cache_key_size(&spec, &spec.input_key_size)`，以及缓存键序列化时
  `out_written_bytes` 指向 `spec` 字段或 `out_bytes` 与 spec/id/输入键重叠。
  不同输出参数之间不得相互重叠（如 `out_halo` 与 `out_input_roi`、`out_bytes`
  与 `out_written_bytes`）；跨类型强制转换构造的别名不属于契约。
- `captraw_buffer_view` 是非拥有视图，`data` 为调用者存储；`size_bytes` 从 data
  起算。支持 `CAPTRAW_PIXEL_FORMAT_RGB32F_LINEAR`（线性 RGB，每像素 3 个 32 位
  float，12 字节）和 `CAPTRAW_PIXEL_FORMAT_RGBA32F_LINEAR`（每像素 4 个 float，
  16 字节）。枚举值固定，不重新编号。float 格式要求 `data` 至少 4 字节对齐、
  `row_stride_bytes ≥ width × bpp` 且为 4 的倍数；允许行尾填充。
- `captraw_buffer_validate` 不读取像素；NULL 视图返回 `INVALID_ARGUMENT`，未知
  格式返回 `UNSUPPORTED_FORMAT`，其余畸形（空 data、非正尺寸、非零 `reserved`、
  对齐/步幅不足、尺寸溢出或 `size_bytes` 不足以容纳末行）返回 `INVALID_BUFFER`。
  `captraw_buffer_alloc` 通过宿主回调紧凑分配，`captraw_buffer_free` 通过同一
  分配器释放。分配结果若未通过校验（典型为宿主返回的指针未按 4 字节对齐），
  库先调用宿主 `free` 回调、清零输出并返回 `INVALID_BUFFER`；分配器回调抛异常
  返回 `INTERNAL`（输出清零）。`captraw_buffer_free` 在调用宿主 `free` 回调**之前**
  保存 `data` 并清零 `*buffer`：回调抛异常时返回 `INTERNAL`，但视图已清空；对清零
  视图重试返回 `OK` 且不再调用 `free`。内存是否已实际释放由宿主回调负责；清零
  视图的释放是成功空操作。
- 矩形是半开区间 `[x, x+width) × [y, y+height)`，允许负坐标；宽高非负且边界不得
  溢出 int32。空结果的规范表示是 `{0,0,0,0}`。`captraw_rect_intersect` 求交；
  `captraw_rect_expand_halo` 按非负 halo 外扩；`captraw_rect_clip_to_bounds` 与
  `[0,width) × [0,height)` 求交；`captraw_roi_map_input` 计算
  `clip(expand(output_roi, halo), input bounds)`。halo 为负或溢出返回
  `INVALID_ARGUMENT`，输出清零。以上函数先读取输入局部副本再写出结果，支持
  出参与同类型入参为同一对象（见上文别名安全说明）。
- 模块 manifest 字段：`id`、`version`、`abi_version`、`backend_mask`、`license`、
  `origin`。字符串是调用方/模块持有的 NUL 结尾 UTF-8，`id` 为 1..127 个
  `[A-Za-z0-9._:-]` 字节；`license`/`origin` 非空；`backend_mask` 是
  `CAPTRAW_BACKEND_FLAG_CPU` / `CAPTRAW_BACKEND_FLAG_VULKAN` 的非零位集。
  `captraw_module_manifest_validate` 检查字段，并在 ABI major 不同或 minor 高于
  本库时返回 `CAPTRAW_ERR_ABI_MISMATCH`（patch 不参与检查）。`license`/`origin`
  只检查非空字节序列，不校验 UTF-8 合法性；`version` 字段不做 semver 语义校验。
- 算子描述符提供 `id`、`version`、`backend`、输入/输出格式、`map_input_roi`、
  `execute` 与不透明 `state`。`captraw_operator_map_input_roi` 调用回调并要求其
  返回规范化裁剪结果与非负 halo，否则返回 `INVALID_OPERATOR`；回调返回的错误码
  原样传播（未知值归一为 `INTERNAL`）。目前只实现 CPU 串行路径；Vulkan 枚举可在
  manifest/描述符中通过静态校验，但执行会返回 `UNSUPPORTED_BACKEND`。
- 取消令牌是 `{user_data, is_cancelled}` 回调；无令牌或无回调视为未取消。算子在
  自己的循环中通过 `captraw_cancel_requested` 协作轮询，并返回
  `CAPTRAW_ERR_CANCELLED`。
- 串行执行器 `captraw_execute_serial` 顺序为：校验描述符（并拒绝非 CPU 后端）→
  校验两个 BufferView 及格式匹配 → 校验选项 → 将请求的输出 ROI 裁剪到输出边界 →
  取消检查 → 调用并核验输入 ROI/halo 映射 → 取消检查 → 输入 ROI 为空时直接成功 →
  同步调用一次 `execute` → 取消检查。描述符/Buffer/格式/选项/ROI 校验失败优先
  返回对应错误。通过校验后，若在输出 ROI 为空分支之前的入口取消检查已请求取消，
  即使输出 ROI 为空也返回 `CANCELLED`；若在映射后、输入 ROI 为空分支之前的取消
  检查已请求取消，即使映射后的输入 ROI 为空也返回 `CANCELLED`。仅当对应取消检查
  未请求取消且 ROI 为空时返回 `OK`，不调用算子、不写输出。执行器不并行、不保留状态。
  空 ROI 短路不执行算子自身的参数 size/数值校验（例如曝光模块的 NaN/越界 EV 或
  3 字节参数经执行器空 ROI 调用会返回 `OK`）；执行器自己的
  `params == NULL && params_size != 0` 校验仍在短路前返回 `INVALID_ARGUMENT`。
  直接调用算子 `execute` 时由回调先校验参数再判空 ROI，坏参数会返回
  `INVALID_ARGUMENT`（见“曝光增益模块”）。
  **失败或取消不保证回滚**：算子可能已写入部分像素，调用方（Core）必须丢弃
  输出/临时结果，重试或提交由上层决定。执行器不重排步幅或做格式转换，调用方需
  提供匹配格式的视图；不保证部分重叠的输入/输出视图语义。
- 演示算子 `captraw_builtin_brightness()` 返回进程生命期静态描述符：
  `captraw.brightness` 1.0.0，CPU，输入输出均为 `RGB32F_LINEAR`，零 halo，逐像素
  `out.rgb = in.rgb * gain`（不裁剪，可超过 1.0）。`params_size == 0` 默认
  `gain = 1.0`；否则要求参数恰为 `captraw_brightness_params` 且 gain 有限、非负。
  只写映射输入区域；与输入/输出等大布局相比，小输入大输出时只处理映射到的左上
  区域，区域外输出保持不变。完全相同的视图可原位处理；算子每行轮询一次取消。

## 缓存键

`captraw_params_hash` 是 **64 位 FNV-1a** 内容指纹（常量 `0xCBF29CE484222325`
与 `0x100000001B3`；空输入允许 data 为 NULL），**仅对已规范序列化的参数字节有效**：
输入必须是固定字节序、无 padding、无未初始化字节、且数值编码固定的字节序列（例如
把 `captraw_brightness_params.gain` 显式编码为 4 字节小端 IEEE-754 位模式）。
不得直接对含 padding/未初始化字节、使用本机端序字段的 C 结构体内存取哈希；内核
不校验 `params_hash` 的计算来源，本骨架也未提供通用参数编码器。它是确定性的、跨
进程稳定的，但**不是加密哈希**，不能抵抗刻意构造碰撞。输入键由调用方提供
（例如对输入内容计算的摘要）；持久缓存若需要抗碰撞保证，应在后续键格式版本中
换用加密摘要（算法变更也受键格式版本 1 约束），而不是把该 64 位指纹当作安全边界。

`captraw_cache_key_serialize` 把以下字段按**小端**、无 NUL、无填充、无平台结构体
布局依赖地写出；总长为 **68 + 算子 id 长度 + 输入键长度** 字节：

| 偏移（字节） | 大小 | 字段 |
|---|---|---|
| 0 | 4 | ASCII magic `CRK1` |
| 4 | 4 | 键格式版本 `u32 = 1` |
| 8 | 4 | 内核 ABI major `u32 = 1` |
| 12 | 4 | 算子 id 字节长度 `u32` |
| 16 | N | 算子 id（ASCII，不含终止 NUL） |
| 16+N | 12 | 算子版本：major、minor、patch（3 × `u32`） |
| 28+N | 8 | 参数哈希 `u64`（来自 `captraw_params_hash` 或约定的同值） |
| 36+N | 4 | 输入键长度 `u32` |
| 40+N | M | 输入键原始字节 |
| 40+N+M | 16 | 输出 ROI：x、y、width、height（4 × `i32`） |
| 56+N+M | 4 | 输入像素格式 `u32` |
| 60+N+M | 4 | 输出像素格式 `u32` |
| 64+N+M | 4 | 后端 `u32` |

输入 ROI 由算子映射根据输出 ROI 和输入尺寸导出（算子版本与参数指纹限定映射行为），
不再单列。spec 校验：
合法算子 id、非空且合法的输出 ROI、非空输入键且长度不超过 `UINT32_MAX`、已知格式
（否则 `UNSUPPORTED_FORMAT`）、已知后端（否则 `UNSUPPORTED_BACKEND`）。先调用
`captraw_cache_key_size` 查询长度；序列化容量不足返回 `BUFFER_TOO_SMALL`、不写任何
字节并把所需长度放入 `out_written_bytes`。该模块只生成键，不实现缓存存储、淘汰或
命中检查。输入先被复制或消费再写输出：`out_bytes` 可与 spec/id/输入键存储重叠
（输入键先以 `memmove` 移到最终槽位、id 先复制到局部缓冲），`out_written_bytes`
可指向 spec/id/输入键存储并在最后写入；`out_bytes` 与 `out_written_bytes` 不得
相互重叠。`params_hash` 别名位于输入字节内、`out_size_bytes` 指向 spec 字段时同样
安全：`out_hash` 通过 `memcpy` 写入，可指向输入字节内已正确对齐的可写 8 字节
存储或一个 `uint64_t` 对象（见公共 ABI 的别名安全说明）。

## DCP 元数据解析（`captraw_dcp_metadata`）

这是 CaptRAW 直接导入固定 ART 源码并大幅精简改写后的第一个独立模块，源码见
`include/captraw/dcp_metadata.hpp` 与 `src/dcp_metadata.cpp`，CMake 构建为始终静态的
`captraw_dcp_metadata`（别名 `captraw::dcp_metadata`，不链接 `captraw_kernel`）。它只依赖
C++17 标准库，没有全局可变状态，不读文件/路径、不做缓存、不依赖 Glib/LCMS/ART
settings/`FILE*`；公共头是 C++ only，不并入 C ABI 总头 `captraw/kernel.h`。

### 切片边界

- 输入是调用方持有的 TIFF 内存流（`parseDcpMetadata(const std::uint8_t *bytes,
  std::size_t size)`）；只读开头的 TIFF 头与 IFD0，不跟随 next-IFD 指针，每个值至多读一次。
  同一个入口**既接受独立 DCP，也接受 DNG 的 TIFF IFD0**：按 TIFF 头中的 IFD0 偏移找到目录，
  读取其中的 DCP 标签（`ColorMatrix1` 等），**可直接读取 DNG IFD0 中嵌入的 DCP 标签**，
  对应固定 ART `DCPProfile(filename)` 对 `.dng` 的读取路径（`DCPMetadata::parse()` 只按 TIFF
  IFD0 解析，不区分扩展名）。
- **不解析 DNG 容器**：不读取/校验其余 DNG 标签语义、其余 IFD（缩略图、SubIFD、原始图像数据）
  或 DNG 私有数据，不查找或提取嵌入的原始数据，也不另写 DNG 专用提取器。**不做**文件/目录
  加载、路径缓存、扩展名策略、相机名匹配或 `DCPStore` 选择；何时把某个文件（例如扩展名为
  `.dng` 且需要嵌入 DCP）的整份字节交给 `parseDcpMetadata` 是上层问题。不会把输入缓冲的
  指针/视图留在返回结果里。
- 本元数据切片只解析元数据，不实现 `DCPProfile::apply`/step2、HSV 表插值、色调曲线求值或
  基线曝光应用；这些纯 CPU 查表/曲线/曝光应用由下文 `captraw_dcp_tables` 切片在“调用者已处于
  DCP 期望的 RGB 空间/标度”的前提下提供（仍不含相机/XYZ/工作空间/ICC 矩阵）。
  `will_interpolate` 对应的真实混表/`findXyztoCamera` 与 ART 像素/画质 oracle 仍不存在；
  `will_interpolate` 只是按 ART 构造器逻辑得到的元数据判断。
- 不合成 ART 对“`ProfileCopyright` 含 `Adobe Systems` 且缺 50940”情形注入的 Adobe
  Camera Raw 默认色调曲线（该内置大数组未导入）；本切片只保留实际存在的 50940 数据，
  `tone_curve` 缺失即 `std::nullopt`。恒等曲线仍保留在 `tone_curve.points` 中，同时
  `is_identity == true`，与 ART `getHasToneCurve()` 对恒等曲线返回 false 的处置区分开。
- 未知/非 DCP 标签（包括 `DNGVersion`、`DNGBackwardVersion`、`CFAPlaneColor`、`BlackLevel`
  等普通 DNG IFD0 标签）作为不透明 12 字节条目跳过，不检查其类型/数量/值偏移，不读取其
  值区，也不存入容器；重复的未知标签也允许。IFD0 条目数上限 1000，表点数上限
  10,000,000，因此不会按未知标签或无界表头分配大数组。跳过未知标签**不会**放松 IFD0
  目录边界/next-IFD 指针存在性或已解析 DCP 标签的严格校验。
- `parseDcpMetadata` 不抛解析异常；只有内存分配失败（`std::bad_alloc`）可能逸出。

### API 与字段

API 在 `namespace captraw::dcp`：`DcpParseStatus`、`dcpParseStatusMessage()`、
`DcpMatrix3`、`HsbModify`、`DcpTableDims`、`DcpHueSatMap`、`DcpLookTable`、
`DcpCurvePoint`、`DcpToneCurve`、`DcpMetadata`、`DcpParseResult`、
`parseDcpMetadata()`、`illuminantTemperature()`。失败时 `status != Ok`、`error` 为可读
诊断（含 IFD 条目序号、标签 id/名称及失败约束），`metadata` 为默认初始化；成功时
`error` 为空且 `color_matrix_1` 有效。`DcpParseStatus` 值为 `Ok`、`InvalidArgument`、
`InvalidHeader`、`InvalidIfd`、`DuplicateTag`、`InvalidTagType`、`InvalidTagCount`、
`TagValueOutOfBounds`、`InvalidTagValue`、`MissingRequiredTag`。

| 标签 | `DcpMetadata` 字段 | 严格要求（类型×数量） | 说明 |
|---|---|---|---|
| 50721 `ColorMatrix1` | `color_matrix_1` | SRATIONAL×9，必有 | 行主序 `DcpMatrix3::values[row*3+col]`，与原 ART 读取顺序一致；缺失返回 `MissingRequiredTag` |
| 50722 `ColorMatrix2` | `color_matrix_2`（optional） | 存在时 SRATIONAL×9 | 原样保留。50779 存在而本标签缺失时不填充 optional；ART 语义会用 `color_matrix_1` 回退 |
| 50778 / 50779 | `calibration_illuminant_1/2`（optional）+ `temperature_1/2` | SHORT×1 | 原始光源号原样保留，未知值不拒绝；温度由 `illuminantTemperature()` 映射，缺失/未知=0.0。50779 的原始值 `0xFFFF` 仍保存，但派生语义视作 ART `short(-1)` 哨兵（无生效的第二光源） |
| 50964 / 50965 | `forward_matrix_1/2`（optional） | 存在时 SRATIONAL×9 | 两个标签各自独立可选 |
| 50708 / 50936 / 50942 | `unique_camera_model` / `profile_name` / `profile_copyright`（optional string） | ASCII，count≥1 | 必须 NUL 结尾，文本在第一个 NUL 截断（同 ART C-string 读取） |
| 50941 `ProfileEmbedPolicy` | `embed_policy`（optional `DcpEmbedPolicy`） | LONG×1，值 0..3 | `AllowCopying`/`EmbedIfUsed`/`NeverEmbed`/`NoRestrictions`；只是嵌入偏好，不是再分发许可 |
| 50937 / 50938 / 50939 / 51107 | `hue_sat_map`（optional `DcpHueSatMap`：`dims`、`encoding?`、`srgb_gamma`、`data1`、`data2?`） | dims LONG×3；Data1/Data2 FLOAT×3·h·s·v；encoding LONG×1 | dims 必须配 Data1；Data/encoding 存在时必须有 dims；Data2 可选；encoding 可选，`srgb_gamma = encoding 存在且值 != 0`；h≥1、s≥2、v≥1、h·s·v≤10,000,000，数据有限 |
| 50981 / 50982 / 51108 | `look_table`（optional `DcpLookTable`：`dims`、`encoding?`、`srgb_gamma`、`data`） | dims LONG×3；Data FLOAT×3·h·s·v；encoding LONG×1 | dims 与 Data 必须同在；encoding 可选；维度与有限性规则同上 |
| 50940 `ProfileToneCurve` | `tone_curve`（optional `DcpToneCurve`：`points`、`is_identity`） | FLOAT，偶数 count≥4 | `points` 为 (x,y) 对，x/y 有限且在 [0,1]，x 严格递增；`is_identity` 表示所有 x==y；不补 Adobe 默认曲线 |
| 51109 `BaselineExposureOffset` | `baseline_exposure_offset`（optional double） | SRATIONAL×1 | 分母必须非零；不做范围裁剪，也不应用曝光 |
| 派生 | `will_interpolate` | — | 按 ART 构造器启发式：两个 forward matrix 都存在且不同、或 50779 存在且不为 `0xFFFF` 时第二套色彩矩阵（50722 缺失则回退 50721）与第一套不同、或两套 HueSat 表均非空且 50779 存在且不为 `0xFFFF` 时为 true |

`illuminantTemperature(uint16_t)` 保留 ART `calibrationIlluminantToTemperature()` 的
固定查表：1/4/9/18/20→5500、2/14→4150、3/17→2850、10/19/21→6500、11/22→7500、
12→6400、13→5050、15→3525、16→2925、23→5000、24→3200；其余（含 0/255/未知）→0.0。

### 严格校验规则与兼容取舍

- TIFF header 必须至少有 8 字节，字节序只接受 `II`（小端）或 `MM`（大端）。magic 接受标准
  TIFF `42`，也接受 RawTherapee/ART 的 `0x4352`（`"RC"`）。后者是扫描 160 个随包样本时
  发现的兼容性事实：**全部 160 个 ART DCP 都是小端且 magic 为 0x4352，而不是 42**；第一版
  只收 42 时 160/160 全被拒，按真实样本放宽为 42 或 0x4352 后全部通过（ART 原实现本身不检
  magic，旧严格检查器也接受两者）。
- IFD0 偏移必须 ≥8 且不超出缓冲区；条目数必须为 1..1000（含端点）；按
  `offset + 2 + count*12 + 4` 检查整个目录（最后 4 字节是 next-IFD 偏移，必须存在但不跟随）。
  12 字节/条目；所有偏移计算使用 64 位中间值防溢出。
- 每个值的大小为 `count × 类型宽度`；≤4 字节内联在条目的值/偏移字段，>4 字节按缓冲区相对
  偏移读取，必须满足 `offset + size ≤ buffer_size`；否则 `TagValueOutOfBounds`。
- 上面列出的 19 个 DCP 标签重复出现即 `DuplicateTag`；未知标签不参与重复判断。所有已解析
  标签零 count 拒绝；固定数量不符、表数据数量不等于 `3·h·s·v` 或曲线奇数/过少 count 拒绝。
- 类型必须严格匹配上表（字符串只接受 ASCII；矩阵只接受 SRATIONAL；光照/编码/策略只接受
  SHORT/LONG；数据/曲线只接受 FLOAT）；不把错误类型静默折算为 0。
- 数值检查：ASCII 必须尾 NUL；SRATIONAL 分母非零；表中所有 FLOAT 有限；曲线点有限、在
  [0,1]、x 严格递增；dims 的 h≥1、s≥2、v≥1、点数乘积不超过 10,000,000（按溢出安全方式
  计算）；表维度/数据/编码的存在关系必须一致。
- 选择保留的兼容行为：50779/50778 的未知光源号不拒绝（仅温度 0.0）；51107/51108 的非 0/1
  值原样保留，仅按 `!= 0` 得到 `srgb_gamma`；50722 可在没有 50779 时存在（保存但
  `will_interpolate` 不看它）；50779 可没有 50722；50939 可没有 50779（仍校验并保存，
  但 `will_interpolate` 按 ART 只在 50779 生效时计第二套表）；恒等曲线保留数据并标
  `is_identity=true`。ART 把 `CalibrationIlluminant2` 的 SHORT 存进有符号 `short`，
  因此原始值 `0xFFFF` 变成 `-1`，与缺失标签共用“无第二光源”哨兵：`DcpMetadata` 仍保留
  原始 `uint16_t`，但 `will_interpolate` 与 `captraw_dcp_tables` 的 `makeHueSatMap`
  都把 50779 缺失或等于 `0xFFFF` 视为第二光源不生效（不读取 `data2`/第二矩阵/第二套表）；
  0、32768、65534、`0xFFFE` 等其它值不是哨兵，仍生效。

### 真实样本扫描（固定 ART 上游）

2026-12-20 用本模块的 smoke 对固定 ART tarball `data/dcpprofiles` 全部 **160 个 `.dcp`**
实际扫描：**160 passed / 0 failed**（分别通过 argv 和 `CAPTRAW_DCP_PROFILES_DIR` 两种入口
各跑一次；纯合成 2437 checks，带真实扫描 2598 checks，0 failures；2026-12-20 本轮合成 DNG
IFD0 用例加入后复跑 argv 入口为 160/160、2598 checks / 0 failures）。约 64 KiB 到约 1.1 MiB
的配置均解析成功。扫描确认的实际类型/数量：160 个均有 50708/50721/50778/
50936/50941，50722 与 50779 各 124 个，50964 有 127 个、50965 有 124 个，50937/50938 各
159 个（dims 90×30×1 有 125 个、6×6×3 有 33 个、90×25×1 有 1 个），50939 有 123 个，
50940 有 127 个（count 4/192/2050/16384），50981/50982/51108 各 55 个（dims 90×30×30，
data 243000），50942 有 126 个，50941 值只有 0（34 个）和 3（126 个），51107 与 51109
在全部 160 个中均缺失；未知标签只见 51110（LONG×1，126 个）与 50932（ASCII×10，51 个），
均被安全忽略。除 0x4352 magic 兼容外，其余严格规则与全部真实样本无冲突；未发现重复关键
标签、零 count、坏类型或越界偏移。该扫描只证明元数据解析接受这些文件，不证明曲线/查表的
像素结果与 ART 一致。

### 合成 DNG IFD0 嵌入 DCP 测试（2026-12-20）

`tests/dcp_metadata_smoke.cpp` 的 `testDngEmbeddedIfd0` 等用例自生成大小端 TIFF IFD0，包含
真实 DNG 标签 `DNGVersion`(50706 BYTE[4])、`DNGBackwardVersion`(50707 BYTE[4])、
`CFAPlaneColor`(50710)、`BlackLevelRepeatDim`(50713)、`BlackLevel`(50714)、
`AsShotNeutral`(50728) 以及 DCP 标签 `UniqueCameraModel`(50708)、`ColorMatrix1`(50721)、
`CalibrationIlluminant1`(50778)、`ProfileName`(50936)。断言解析出预期的机型/配置名/矩阵/
光源温度，非 DCP DNG 标签不影响结果；混入 count `0xFFFFFFFF`/未知 type/越界 value offset
（含 count 4096 且 value offset 恰在 buffer EOF 之后）的未知标签时安全跳过且不读其值。
无 DCP 标签的普通 DNG-like IFD0 返回 `MissingRequiredTag`；截断 IFD0/缺少 next-IFD 指针
仍返回 `InvalidIfd`，截断已解析 DCP 值返回 `TagValueOutOfBounds`（只截掉末尾未知标签 payload
时仍 Ok，因为其值不被读取）；DNG 内畸形 DCP 标签（错误 type、零 count、ColorMatrix1
偏移越界、重复 `ProfileName`、ToneCurve NaN、`ProfileEmbedPolicy=4`）仍严格拒绝。
**这些是合成字节流测试，尚未用真实 DNG 文件/真实 DNG 语料验证**，也不证明 DNG 容器其余
部分、嵌入原始数据提取、路径/扩展名策略或 ART 渲染像素。

## DCP 查表、HSV 与 Adobe 色调曲线（`captraw_dcp_tables`）

这是第二个直接导入固定 ART 源码并大幅精简改写的独立模块，源码见
`include/captraw/dcp_tables.hpp` 与 `src/dcp_tables.cpp`，CMake 目标为始终静态的
`captraw_dcp_tables`（别名 `captraw::dcp_tables`，PUBLIC 链接 `captraw_dcp_metadata`，
不链接 `captraw_kernel`）。它只用 C++17 标准库，没有全局可变状态、线程/OpenMP、文件
I/O 或缓存，不依赖 ART 运行时、Glib、LCMS、ICCStore、ColorTemp、Imagefloat 或
`native/`；公共头是 C++ only，不并入 C ABI 总头 `captraw/kernel.h`。测试
`tests/dcp_tables_smoke.cpp` 为 CaptRAW 自写，不含 ART 测试源码。

### 切片边界与标度

- RGB 输入/输出是 ART DCP 管线使用的 **0..65535 float 标度**（0 黑、65535 白，不是
  0..1 归一化）。调用者必须已处于 DCP 表期望的 RGB 空间：在 ART 中相当于相机 RGB 先经过
  相机→ProPhoto 矩阵、并且已经启用 ProPhoto/单位工作空间转换；本切片**不实现**相机/
  XYZ/ProPhoto/工作空间/ICC 矩阵、`pre_mul`/相机白平衡矩阵、`ICCStore` 或任何 ICC 处理。
- HSV：`h` 为 0..6 圈（1 圈 = 60°，6 = 360°），`s`、`v` 为 0..1。DCP 表的 `hue_shift`
  保持原始“度”单位：`hueInterpolate()` 与 `makeHueSatMap()` 按度工作，`applyHsdTable()`
  在加回 `h` 前乘 `6/360`（与 ART `hsdApply` 一致）。`s`/`v` 的缩放不裁剪，裁剪只发生在
  下文明确列出的 LookTable/step2 位置。
- 白平衡温度参数是 double 开尔文，单位同 ART `ColorTemp::getTemp()`；只使用数值，不存在
  `ColorTemp` 类。`preferred_illuminant` 例行语义：0 自动、1 第一套、2 第二套；ART 只对
  1/2 做特殊判断，其它值（含越界值）都走自动温度路径，本模块同样不拒绝其它值。
- **不包含**：相机/XYZ/工作空间矩阵、ICC、默认 Adobe 曲线注入、DNG 容器解析或内嵌 DCP 提取（元数据由 `captraw_dcp_metadata` 从 TIFF IFD0 读取，本切片只消费 `DcpMetadata`）、
  线程、最终像素 oracle；也不声称与完整 ART 渲染像素一致。

### API 与语义

API 在 `namespace captraw::dcp`：`DcpTablesStatus`（`Ok`、`InvalidDimensions`、
`DataSizeMismatch`、`InvalidToneCurve`）、`dcpTablesStatusMessage()`、
`rgbToHsvDcp()`、`hsvToRgbDcp()`、`hueInterpolate()`、`DcpTableInfo`、
`makeHueSatTableInfo()`、`makeLookTableInfo()`、`applyHsdTable()`、`makeHueSatMap()`、
`AdobeToneCurve`、`applyHueSatMap()`、`DcpApplyOptions`、`applyDcpTables()`。

- **`rgbToHsvDcp(r,g,b,h,s,v)`**：ART `Color::rgb2hsvdcp` 的原样规则。最小通道 `< 0`
  时返回 `false` 且不写 `h/s/v`（ART 因此跳过 LUT）；`|max-min| < 0.00001` 走灰色分支
  `h=s=0`（零最大通道也不会除零，`v=max/65535`）；否则 `s=del/max`、按最大通道选择
  `h=(g-b)/del`、`2+(b-r)/del` 或 `4+(r-g)/del`，负值 `+6`、`>6` 时 `-6`。
  **`hsvToRgbDcp(h,s,v,r,g,b)`**：ART `Color::hsv2rgbdcp` 的省一次除法版本，内部
  `v*65535`，`sector=trunc(h)`，1..5 扇区与 default 红色分支、`p/vs/q/t` 运算顺序一致；
  不裁剪 `s/v`。对 ART 契约外的输入，非有限 `h` 返回 `(0,0,0)`，超出 int 可表示范围的
  `h` 先 `fmod(...,6)`，避免 ART 的未定义 float→int；其余范围按 ART 扇区/小数计算。
- **`hueInterpolate(w0,hue0,w1,hue1)`**：ART `dcp.cc` 的 `hue_interpolate`（源自 dcamprof）
  的字面 float 移植，输入先 `fmod(.,360)`（保留被除数符号），`h1>h2` 时交换并把 `d`
  取反，`d>180` 时执行 ART 的 `h1+=360; fmod((w0*w1)*h1 + w1*(h2-h1), 360)` 分支，
  否则 `w0*h1 + w1*h2`。参数是原始权重；没有换成普通线性插值。注意 `d>180` 分支就是
  上游公式（看起来不合直觉，但本切片按固定 ART 源码保留，测试用手算值 82.5、64.375、
  37.5 等锁定）。
- **`DcpTableInfo` / `makeHueSatTableInfo()` / `makeLookTableInfo()`**：对应 ART
  `DCPProfile::HsdTableInfo`。给定 `h×s×v`：`pc.h_scale = h<2 ? 0 : h/6`，
  `s_scale=s-1`、`v_scale=v-1`、`max_hue_index0=h-1`、`max_sat_index0=s-2`、
  `max_val_index0=v-2`、`hue_step=s`、`val_step=h*s`、`array_count=h*s*v`，
  `srgb_gamma` 取元数据的 `srgb_gamma`（encoding 标签存在且非 0）。校验 `h>=1、s>=2、
  v>=1`、各维度与乘积在 int/uint32/size 限制内（溢出安全）且 `data.size()`（`data1`）
  等于乘积，否则返回 `InvalidDimensions` / `DataSizeMismatch` 且不写 `out`。
  **固定 ART commit 没有给原始表项加 hue 基值或 1.0 基础 scale**：`DCPProfile` 构造器把
  DCP raw floats 原样存进 `deltas_1`/`deltas_2`/`look_table`，`makeHueSatMap` 直接混合
  raw 表，`hsdApply` 把插值出的 `hue_shift` 加到 `h`、把 `sat_scale`/`val_scale` 乘到
  `s`/`v`。本模块照此直接使用 raw 表项，不额外加基值。
- **`applyHsdTable(info, table, h, s, v)`**：ART `hsdApply` 的两条路径。`val_divisions<2`
  为 2.5D：对第一 value 层的 `h×s` 网格双线性，`h_index0` 从 `trunc(h*h_scale)` 起并在
  `>=max_hue_index0` 时回绕到 row 0（`h_fract0/fract1` 按回绕后的 index 重新计算），
  `s_index0` 夹到 `[0,max_sat_index0]`，超过最后一个饱和列时 `s_fract1>1` 做外推；
  `hue_shift` 在 hue 和 sat 方向都用 `hueInterpolate` 混合，sat/val scale 线性混合。
  `val_divisions>=2` 为 3D：先按 `srgb_gamma` 用 ART `gammatab_srgb1[v*65535]` 编码
  `v`，`v_scaled=v_encoded*(val_divisions-1)`，在 `v` 层间做三线性/嵌套
  `hueInterpolate`（h→v 先、再与 sat 混合），最后 `hue_shift*=6/360`、`h+=hue_shift`、
  `s*=sat_scale`；`srgb_gamma` 为真时 `v=igammatab_srgb1[v_encoded*val_scale*65535]`，
  否则 `v*=val_scale`。`srgb_gamma` 表用上游 `gamma2`/`igamma2` 双精度公式按需计算
  65536 个 float 表项，并按 ART `LUTf::operator[](float)` 的截断索引/线性插值/无裁剪
  外推语义取值（没有全局表）。ART 的 2.5D+`srgb_gamma` 只在末尾做 inverse，不在开头
  forward encode；本模块保留这一实际行为（随包 2.5D 表无 encoding）。数组越界/不一致的
  `info` 或 `table.size()!=array_count` 或非有限 `h/s/v` 时返回 `false` 且不改写 HSV；
  合法表的负/超大有限 hue 与 ART 对 `(-1,0)` 的截断一致并对更极端值安全折叠到首行。
- **`makeHueSatMap(metadata, temperature, preferred)`**：无表/`data1` 空→空；无可用
  `data2`→`data1`；首选 1→`data1`，首选 2→`data2`（其它值走自动）；温度任一 `<=0` 或
  相等→`data1`；否则按 ART `reverse = t1 > t2`、`t1=min/t2=max`、`wb<=t1 -> mix=1`、
  `wb>=t2 -> mix=0`、中间 `mix=(1/T-1/t2)/(1/t1-1/t2)`，`reverse` 时 `mix=1-mix`；
  `mix>=1→data1`、`mix<=0→data2`；否则 `w1=(float)mix`、`w2=1-w1`，
  `hue_shift=hueInterpolate(w1,d1,w2,d2)`，`sat/val` 为 float 线性混合。
  `data2` 仅在 **50779 存在且不为 `0xFFFF`** 且尺寸与 `data1` 一致时生效（`0xFFFF` 是
  ART signed-short 的 `-1` 哨兵；显式首选 2 也回退 `data1`）。尺寸不一致/空 `data2`
  回退 `data1`；非有限白平衡温度防御性回退 `data1`（ART 无此检查，NaN 会污染插值）。
- **`AdobeToneCurve`**：`build(DcpToneCurve)` 等价于 ART `DCPProfile` 构造 + 
  `ToneCurve::Set`。若所有点精确满足 `x==y`（忽略 `is_identity` 标志，按点计算；等价ART
  `curve_is_linear`）→ `Ok` 且 `ready()==false`，`apply` 为空操作；否则 N==2 为线性曲线，
  N>2 为自然三次样条（通过控制点，含 ART `DiagonalCurve` 的“所有 |x-y|<0.000009 且端点
  (0,0)/(1,1)”恒等回退，此时 `getVal(t)==t`）；LUT 为 65536 个 float：
  `LUT[i]=float(getVal(float(i)/65535.f))*65535.f`。曲线点非有限、越界 [0,1]、少于 2 点或
  x 不严格递增时返回 `InvalidToneCurve` 并清空 LUT。CaptRAW 非有限数值守卫：即使点有限、
  在 [0,1] 且 x 严格递增，若极小 x 间距/极端间隔使自然样条系数（`ypp`）或采样后存入
  float LUT 的任一值非有限（Inf/NaN），也返回 `InvalidToneCurve`、`ready()==false` 且
  不保留任何 NaN/Inf 表项（原先有效的 LUT 一并清空）；正常样条与有限输出的小间距曲线
  不受影响。`apply(r,g,b)` 按 ART
  `AdobeToneCurve`：先以 `LIM(.,0,65535)`（白点 `whitept=65535`，白系数 1）裁剪，再按
  r/g/b 七种大小顺序分支；`RGBTone` 把最大/最小通道过 LUT，中间通道按
  `g' = b' + (r'-b')*(g_old-b_old)/(r_old-b_old)` 保持色相比例；`g==b` 分支两个通道过
  LUT 后令 `b=g`。LUT 索引为 float 时线性插值，`<0`/NaN 取 `LUT[0]`，`>65534` 取
  `LUT[65535]`（ART `LUT_CLIP_BELOW|LUT_CLIP_ABOVE`）；不是逐通道独立 LUT。对象自身持有
  约 256 KiB LUT，无共享状态。
- **`applyHueSatMap(metadata, temperature, preferred, r,g,b)`**：仅做 ART `apply()` 的
  HueSatMap 段（无矩阵）：`rgbToHsvDcp` 若返回 false（负 RGB）则像素不变；`hsdApply(base
  table)`；`h` 以 `+6/-6` 回绕一次；`hsvToRgbDcp` 写回。表缺失/空→`Ok` 空操作；畸形表→
  返回错误且像素不变。与 LookTable 路径不同，这里 `hsdApply` 后**不裁剪** `s/v`（ART
  `apply()` 如此）。
- **`DcpApplyOptions`**：`apply_baseline_exposure=true`、`apply_look_table=true`、
  `apply_tone_curve=true`、`apply_hue_sat_map=false`、`hue_sat_base_table=nullptr`。
  表/曲线缺失、LookTable data 空、tone curve 全 x==y 或对应选项关闭时该阶段不激活
  （等价 ART `setStep2ApplyState` 里 `look_table.empty()`/`!has_tone_curve` 的关闭）。
  开启 `apply_hue_sat_map` 时可直接提供调用者给定的最终 base table（如自己选好的
  data1/data2 或 `makeHueSatMap` 结果；尺寸必须等于 `h*s*v`），为空指针时才内部调用
  `makeHueSatMap(metadata, temperature, preferred)`；`metadata.hue_sat_map` 缺失或
  `data1` 空时该阶段跳过。
- **`applyDcpTables(metadata, temperature, preferred, options, r,g,b)`**：顺序与 ART
  `apply()` HueSatMap 段 → `step2ApplyTile` 一致：可选 HueSatMap 段；baseline
  `exp_scale = powf(2, (float)offset)`（仅启用且有 offset 时，否则 1）；若 LookTable 与
  tone curve 都未激活则只做 `r*=exp_scale`（factor==1 不动，快路径不裁剪负值/大于 65535
  的值）；否则乘 `exp_scale` → 每通道 `max(.,0)` → 若 LookTable 激活则 `FCLIP` 到
  `[0,65535.5]`、HSV、`hsdApply(look_table)`、`CLIP01` s/v、`h` 回绕一次、
  `hsvToRgbDcp` → 若 tone curve 激活则 `AdobeToneCurve::apply` → 写回。所有请求到的表/
  曲线在第一次改写 RGB 前完成校验；畸形时返回 `Ok` 以外的状态且 `r/g/b` 不变。未请求的
  畸形表被忽略。内部计算 HueSat base table 时 `std::bad_alloc` 可抛出；其余公开函数按
  头文件声明为 `noexcept` 或只可能在返回 vector 时分配。
- **空/畸形输入行为**：空 `DcpMetadata` 是合法恒等（无表、无曲线、无 baseline）；
  `DcpTableInfo` 不一致或表大小不匹配一律拒绝且不改写出参；非有限 HSV 被拒绝；
  LookTable/tone 路径对非有限像素沿用 ART 的 `max(.,0)`/`FCLIP`/`LIM` 比较顺序
  （NaN 会变成 0 再进后续阶段），而 HueSatMap-only 路径对非有限 RGB 留在 HSV 阶段不处理；
  非有限 baseline offset 按浮点 IEEE 语义传播（解析器本身拒绝非有限 offset）。

### 与 ART 的对应、差异与未验证风险

- 对应关系：HSV ← `color.h` `rgb2hsvdcp`/`hsv2rgbdcp`；sRGB 1 表 ← `color.cc`
  `gammatab_srgb1`/`igammatab_srgb1` 与 `gamma2`/`igamma2`；`hueInterpolate`/
  `makeHueSatMap`/`hsdApply`/`step2ApplyTile`/表几何 ← `dcp.cc`；`AdobeToneCurve`
  `Apply`/`RGBTone`/`setLutVal` ← `curves.h`；LUT 填充 ← `curves.cc` `ToneCurve::Set`；
  样条/线性/恒等求值 ← `diagonalcurves.cc`；float LUT 索引 ← `LUT.h`；`LIM` 比较顺序 ←
  `rt_math.h`；`DCT_Spline` ← `utils/curvetypes.h`。
- 有意安全差异（仅对 ART 会未定义/依赖解析器保证的输入）：越界/非有限元数据由状态码拒绝；
  非有限/超出 int 范围的 hue、NaN 表索引、非有限白平衡温度有防御性处理（见头文件逐函数
  注释；非有限白平衡温度回退 `data1` 是 CaptRAW 新增约定）。合法 DCP 数据上的公式、
  扇区/裁剪方向、浮点运算顺序尽量逐行保持；但本轮**没有**把模块链接进 ART、没有运行
  ART 完整渲染，也没有真实 DNG/ART 像素 oracle；`tests/dcp_tables_smoke.cpp` 的期望全部
  来自手算或测试内独立公式/参考实现，只能证明与本切片规格一致，**不能**宣称已与 ART
  像素一致。
- 真实 ART DCP 的元数据已被 `captraw_dcp_metadata` 接受（160/160），但本模块尚未对
  这些真实表做逐像素/逐表项的 ART 差分；`srgb_gamma` 的 2.5D 行为是按固定 ART 源码
  的明显分支保留（可能看起来反直觉），若未来上游修正需同步复核。

## DCP 相机色彩矩阵（`captraw_dcp_color`）

这是第三个直接导入固定 ART 源码并精简改写的 DCP 模块，源码见
`include/captraw/dcp_color.hpp` 与 `src/dcp_color.cpp`，CMake 目标为始终静态的
`captraw_dcp_color`（别名 `captraw::dcp_color`，PUBLIC 链接 `captraw_dcp_metadata`，
不链接 `captraw_kernel`）。只依赖 C++17 标准库，没有全局可变状态、ICCStore、ColorTemp、
DCPProfile、Imagefloat、ART settings/OpenMP 或 `native/` 依赖；公共头是 C++ only，
不并入 C ABI 总头 `captraw/kernel.h`。测试 `tests/dcp_color_smoke.cpp` 为 CaptRAW 自写。

- **范围与 API**（`namespace captraw::dcp`）：矩阵/色度辅助 `invert3x3`、
  `multiply3x3`、`multiply3x3v3`、`mix3x3`、`mapWhiteMatrix`、`xyzToXy`、`xyToXyz`、
  `xyCoordToTemperature`；相机颜色链接 `computeCameraNeutral`、`findXyztoCamera`、
  `neutralToXy`、`makeXyzCam`（双光源混用、forward-matrix 路径与 Bradford 回退）。
  `makeXyzCam` 的输入为解析后的 `DcpMetadata`、显式 `DcpWhiteBalance{temperature,
  multipliers}`（不依赖 `ColorTemp`）、`pre_mul`、`cam_wb_matrix`、
  `preferred_illuminant` 与 `use_forward_matrix`，结果写
  `DcpXyzCamResult{camera_to_xyz, neutral, white_xy}`；错误以 `DcpColorStatus`
  （`Ok`、`NoColorMatrix`、`SingularMatrix`、`InvalidInput`、`InvalidInterpolation`）与
  `dcpColorStatusMessage()` 返回且不改写出参。`xyz_sRGB`（D50 适配）、`prophoto_xyz`、
  `xyz_prophoto` 常量取自 ART `iccmatrices.h`；最终 `rgb_cam` 求逆沿用
  `RawImageSource::inverse33` 的算术。
- **出处、差异与边界**：固定 ART commit
  `1e0e12c62e4f329d30bb5624d62a23a663ffbe6b` 的 `src/engine/dcp.cc`/`dcp.h`/
  `iccmatrices.h`/`rawimagesource.cc`，清单见
  [docs/ART-IMPORTS.json](../docs/ART-IMPORTS.json) 的 `dcp-color` 记录。这是相机颜色
  矩阵切片：**不包含** ICC/工作空间/ProPhoto 矩阵组装、`DCPProfile::apply` 或像素处理、
  DNG 容器解析或内嵌 DCP 提取（元数据由 `captraw_dcp_metadata` 从 TIFF IFD0 读取）或 ART 像素/矩阵运行时 oracle。有意安全差异：奇异或不可逆矩阵、
  非法插值、非有限输入返回 `DcpColorStatus` 状态而不写出参。ART 的 `invert3x3` 仅在
  `settings->verbose` 时才会对 `|det| < 1e-10` 记录并回退原矩阵；普通构建会继续除以
  小 det 产生巨大值/Inf/NaN，本实现无条件按阈值或非有限 det 拒绝。行和/行 scale 或
  `neutralToXy` 的 `inverse(camera)*neutral` 等中间量非有限，以及最终结果非有限，返回
  `InvalidInput`；求逆失败（含最终 `inverse33`）或有限数值零行和返回 `SingularMatrix`。
  `neutralToXy` 在 30 次不收敛时取末两次估计平均；极端温度/色度值走各辅助函数的显式
  防御分支。测试期望来自手算/独立参考实现，只证明与本切片规格一致，**不能**宣称已与
  ART 渲染像素或真实 DCP 的矩阵结果做过 oracle 对照。

## 白平衡色温模型（`captraw_colortemp`）

这是第四个直接导入固定 ART 源码并精简改写的模块，源码见 `include/captraw/colortemp.hpp`
与 `src/colortemp.cpp`，CMake 目标为始终静态的 `captraw_colortemp`（别名
`captraw::colortemp`，不链接 `captraw_kernel` 或其它模块）。只依赖 C++17 标准库，无全局
可变状态、线程、文件 I/O 或 rtengine/sleef/Glib 依赖；公共头是 C++ only，不并入 C ABI
总头 `captraw/kernel.h`。测试 `tests/colortemp_smoke.cpp` 为 CaptRAW 自写。

- **范围与 API**（`namespace captraw::color`）：`ColorTemp` 把温度（K）、green（相对
  G 增益）与 equal（洋红/绿均衡）转换为 RGB 乘子，并提供逆搜索。保留 CIE 1931 2° 观察者
  与 D 日光 `s0/s1/s2` 表、黑体/日光分支（`INITIALBLACKBODY = 4000 K`）、7000/25000 K
  分段、温度模式与原始乘子模式、范围 `MINTEMP/MAXTEMP = 1500/60000`、
  `MINGREEN/MAXGREEN = 0.02/10`、`MINEQUAL/MAXEQUAL = 0.8/1.5`、clamp/`clipped()`、
  equal 死区与相等比较。入口包括默认构造、`ColorTemp(double equal)`、温度模式四参构造
  `(temperature, green, equal, model)`、乘子构造 `(mulr, mulg, mulb[, equal])`、
  `update`、`useDefaults`、`getTemp`/`getGreen`/`getEqual`/`getMultipliers`、`mul2temp`
  二分逆搜索与 `operator==`/`!=`。
- **出处、差异与边界**：固定 ART commit
  `1e0e12c62e4f329d30bb5624d62a23a663ffbe6b` 的 `src/engine/colortemp.h`/
  `colortemp.cc` 与 `iccmatrices.h` 的 `sRGBd65_xyz`，清单见
  [docs/ART-IMPORTS.json](../docs/ART-IMPORTS.json) 的 `colortemp` 记录。有意差异：
  非有限参数抛 `std::invalid_argument`（`update` 不改对象、`mul2temp` 不改写出参）；
  `equal` 在入口立即 clamp 并置 `clipped()`；`model` 只接受上游调用者实际使用的
  `"Custom"`/`""`，其它字符串抛出而非被忽略；三 double 构造是原始乘子模式，温度模式
  必须使用带 `model` 的四参构造；`std::exp` 替代 sleef `xexp`（同公式，仅浮点舍入
  差异）。4000 K 附近黑体/日光分支有跳变，反演非唯一（例如 3950 K 可能反解为约 4045 K
  并由 green 补偿），因此不能要求该区域的 `getTemp()`/`getGreen()` 在几 K 内往返；
  `getMultipliers()` 仍按该组参数复现归一化乘子（误差受二分分辨率与端点限制）。
  **不包含** ICC/工作空间/像素白平衡应用、ART 运行时重定向或 ART 像素 oracle；测试
  快照来自对固定 ART 公式的独立 Python 实现及解析恒等式，不是 ART 运行时对照。

## prepared DCP profile 与像素应用（`captraw_dcp_apply`）

这是第五个直接导入固定 ART 源码并大幅精简改写的模块，源码见
`include/captraw/dcp_apply.hpp` 与 `src/dcp_apply.cpp`，CMake 目标为始终静态的
`captraw_dcp_apply`（别名 `captraw::dcp_apply`，PUBLIC 链接 `captraw_dcp_tables` 与
`captraw_dcp_color`，传递链接 `captraw_dcp_metadata`，不链接 `captraw_kernel` 或
`captraw_colortemp`）。只依赖已导入的 DCP 模块与 C++17 标准库，没有全局可变状态、线程、
文件/ICCStore、ColorTemp、Imagefloat、ART settings/logging、DCPStore 或 `native/`
依赖；头是 C++ only，不并入 C ABI 总头 `captraw/kernel.h`。测试
`tests/dcp_apply_smoke.cpp` 为 CaptRAW 自写，不是 ART 测试。

### 两阶段语义、空间与标度

- RGB 一律是 ART DCP 管线的 **0..65535 float 标度**（0 黑、65535 白），不是归一化
  0..1，也不宣称接受任意 HDR 0..1 数据。**相机 RGB** 是 ART 交给 `DCPProfile::apply`
  的线性相机信号（已按 raw loader 的方式处理 WB/`preMul`）；**工作空间 RGB** 是由调用者
  工作空间矩阵选定的线性 RGB 空间。
- **`applyCameraRgb()` = ART `DCPProfile::apply`**（相机 RGB → 工作空间 RGB）：
  `makeXyzCam(use_fwd_matrix = hueSatActive || 请求的 LookTable 开关)` 得 `xyz_cam`；
  无活动 HueSatMap 时走快路径 `(workingSpaceInverse * xyz_cam) * camera`，不裁剪、不做
  ProPhoto 转换；有活动 HueSatMap 时先 `prophoto_xyz * xyz_cam` 转到 ProPhoto，对
  `rgbToHsvDcp` 返回 true（最小通道非负）的像素应用预备好的 HueSat 基表、`h` 用
  `+/-6` 回绕一次再 `hsvToRgbDcp`（负值像素跳过表，只过矩阵），最后
  `workingSpaceInverse * xyz_prophoto` 回到工作空间；此阶段不裁剪 `s/v` 或 RGB。
- **`applyWorkingSpaceStep2()` = ART `setStep2ApplyState` + `step2ApplyTile`**（工作空间
  RGB → 工作空间 RGB）：`bl_scale = powf(2, (float)baseline_offset)`（仅开关开且有
  51109 时，否则 1）；LookTable 与 tone curve 都未激活时只乘 `bl_scale`（`==1` 直接
  返回；不裁剪负值/大于 65535 的值、也不做工作空间转换——ART 快路径）；否则依次：
  乘 `bl_scale` →（非 ProPhoto 时）`prophoto_xyz * workingSpaceMatrix` 转到 ProPhoto →
  每通道 `max(x, 0)` → 若 LookTable 活动：`FCLIP(0..65535.5)`、RGB→HSV、`applyHsdTable`
  (LookTable)、`CLIP01(s)`/`CLIP01(v)`、hue 回绕一次、HSV→RGB → 若 tone curve 活动：
  Adobe `RGBTone`（先 `LIM` 到 0..65535，LUT 浮点索引，保色相公式）→ （非 ProPhoto
  时）`workingSpaceInverse * xyz_prophoto` 回工作空间。输出保持 working-space RGB。
- **`applyComplete()` = 先 `applyCameraRgb()` 再 `applyWorkingSpaceStep2()`**，各一次、
  按 ART 顺序。非 ProPhoto 工作空间时它包含 ART 的两次转换：apply 阶段的
  相机→（HueSat 活动时经 ProPhoto）→工作空间，以及 step2 阶段工作空间→ProPhoto→
  工作空间（Look/Tone 前后）；**不要**再对输出调用任一阶段（重复调用会重复应用 baseline/
  tone/look），也不要把相机 RGB 直接传给 step2。`is_pro_photo=true` 时 step2 跳过自己的
  往返转换（`already_pro_photo`）。
- **工作空间矩阵方向**（严格按 ART `src/engine/iccstore.cc`）：
  `working_space_matrix == ICCStore::workingSpaceMatrix(name)`（内部 `wMatrices`，如
  `xyz_sRGB`/`xyz_prophoto`）把**线性工作空间 RGB → XYZ D50**（`xyz = M * rgb`，
  列是 R/G/B 原色在 XYZ D50 的坐标）；`working_space_inverse_matrix ==
  ICCStore::workingSpaceInverseMatrix(name)`（内部 `iwMatrices`，如 `sRGB_xyz`/
  `prophoto_xyz`）把 **XYZ D50 → 线性工作空间 RGB**（`rgb = Minv * xyz`）。注意 ART
  的 `xyz_prophoto` 是 RGB→XYZ，`prophoto_xyz` 是 XYZ→RGB，名称方向与直觉相反。
  `is_pro_photo=true` 等价于 ART `working_space == "ProPhoto"`（step2 的
  `already_pro_photo`）；apply 仍照 ART 使用这两个矩阵。`proPhotoWorkingSpace()` 返回
  `{matrix=xyz_prophoto, inverse_matrix=prophoto_xyz, is_pro_photo=true}`；
  `sRgbWorkingSpace()` 返回 ART 的 D50 适配 sRGB 对 `{xyz_sRGB, sRGB_xyz}`（非 D65 表），
  `is_pro_photo=false`。两矩阵由调用者显式给出；`prepareDcpApply()` 检查它们有限且可逆
  （`invert3x3` 阈值），但**不**核对它们是否互为逆矩阵（ART 自带 float 常量本身只近似
  互逆）；零初始化的 `DcpWorkingSpace` 会返回 `SingularMatrix`。
- **开关与自动 disable**（`DcpApplySettings`，默认全开，语义同 ART 调用者传给
  `apply`/`setStep2ApplyState` 的四个参数）：
  `apply_hue_sat_map` 开启且 metadata 有非空 HueSat `data1` 时，`prepareDcpApply()`
  用 `makeHueSatMap(metadata, temperature, preferred)` **一次**算出基表；基表为空则
  自动 disable，走快矩阵路径。`apply_look_table` 开启且 LookTable data 非空时
  `lookTableActive`；空表按 ART `look_table.empty()` 自动 disable。
  `apply_tone_curve` 开启且曲线至少一个点 `x != y` 时构建 65536 项 `AdobeToneCurve`
  LUT；全 `x == y` 的恒等曲线按 ART `curve_is_linear` 视为无曲线（points 决定，不看
  `DcpToneCurve::is_identity` 标志）。`apply_baseline_exposure` 开启且 tag 51109 存在时
  `baselineScale() = 2^offset`，否则 1。`hasHueSatMap()`/`hasLookTable()`/
  `hasToneCurve()`/`hasBaselineExposureOffset()` 保留 ART getter 的“metadata 存在”含义，
  与对应的 `*Active()` 区分。`needStep2() == toneCurveActive || lookTableActive ||
  baselineScale()!=1`（ART `needStep2` 不检查 ProPhoto）。
- **Forward 路径选择**按 ART `apply()`：`use_forward_matrix = hueSatActive ||
  settings.apply_look_table`，其中第二项是**调用者请求开关的原始值**，即使 metadata
  没有 LookTable 也会请求 forward 路径（ART 只在 `setStep2ApplyState` 里检查
  `look_table.empty()`）。有 ForwardMatrix1/2 且被选中时 `makeXyzCam` 优先用 forward
  矩阵；否则用 ColorMatrix 的 Bradford 回退。`preferred_illuminant`：1 第一套、2 第二套、
  其它值（含 0）自动按温度插值，同一值传给 `makeHueSatMap` 与 `makeXyzCam`；第二光源
  仅在 tag 50779 存在且非 `0xFFFF` 哨兵时生效（`preferred=2` 在 data2 不可用时回退
  data1）。
- **White balance 桥接**：`DcpPrepareInput::white_balance` 是 `DcpWhiteBalance{temperature,
  multipliers}`，即 ART `ColorTemp::getTemp()` 与 `getMultipliers(r,g,b)` 的值；本模块
  不包含/不链接 ColorTemp。调用方可写 `captraw::color::ColorTemp ct(t, g, e, "Custom");
  double r,g,b; ct.getMultipliers(r,g,b); input.white_balance = {ct.getTemp(), {r,g,b}};`。
  `pre_mul` 与 `cam_wb_matrix` 同 ART `makeXyzCam` 的 `pre_mul`/`cam_wb_matrix` 语义。

### API、准备与错误保证

- API（`namespace captraw::dcp`）：`DcpApplyStatus`、`dcpApplyStatusMessage()`、
  `DcpWorkingSpace`、`proPhotoWorkingSpace()`、`sRgbWorkingSpace()`、`DcpApplySettings`、
  `DcpPrepareInput`、`DcpPreparedProfile`（可拷贝/移动的值类型；只读 getters：
  `valid()`、`has*/ *Active()`、`baselineScale()`、`needStep2()`、
  `workingSpaceIsProPhoto()`、`cameraToXyz()`、`whiteXy()`）、`prepareDcpApply()`、
  `applyCameraRgb()`、`applyWorkingSpaceStep2()`、`applyComplete()`、`DcpTile` 与
  `applyCameraRgbTile()`/`applyWorkingSpaceStep2Tile()`/`applyCompleteTile()`。
- **准备一次**：`prepareDcpApply(metadata, input, out)` 完成 ART 构造器/apply 设置/
  setStep2ApplyState 的全部逐 profile 工作：`makeXyzCam`、HueSat 基表与 `DcpTableInfo`、
  LookTable 副本与几何、`AdobeToneCurve` LUT、baseline scale、以及工作空间↔ProPhoto
  矩阵（float[3][3]，按 ART 的 float 累加顺序：`fast = workingInverse * xyz_cam`、
  `cameraToProPhoto = prophoto_xyz * xyz_cam`、`proPhotoToWorking =
  workingInverse * xyz_prophoto`、`workingToProPhoto = prophoto_xyz *
  workingSpaceMatrix`，最后一项仅在 `!is_pro_photo` 时构建，同 ART）。
  之后所有像素调用只读 prepared state，**不**重算 LUT/基表、不分配、不抛异常（全部
  `noexcept`）、无线程/全局状态；同一 `DcpPreparedProfile` 可复用于任意多像素/tile，
  拷贝/移动后结果一致。
- **准备顺序/错误优先级**：(1) ColorMatrix1 有限且非全零（`InvalidInput` /
  `NoColorMatrix`）；(2) 工作空间两矩阵有限且可逆（`InvalidInput`/`SingularMatrix`）；
  (3) 请求的 HueSat 几何/基表（`InvalidTableDimensions`/`TableSizeMismatch`/
  `InvalidTableData`）；(4) 请求的 LookTable（同上）；(5) 请求的 tone curve
  （`InvalidToneCurve`）；(6) 请求的 baseline offset 有限且 `2^offset` float 有限
  （`InvalidInput`；极负但有限使 `powf` 下溢为有限 0 时接受）；(7) `makeXyzCam`
  （`NoColorMatrix`/`SingularMatrix`/`InvalidInput`/`InvalidInterpolation`）；
  (8) float 工作矩阵构建与非有限检查（`InvalidInput`）。未请求的畸形表/曲线/offset
  被忽略。**任一步失败都不修改 `out`**：plan 在局部构建，仅成功时 move 赋给 `out`；
  `std::bad_alloc` 被捕获为 `OutOfMemory`，其它意外异常为 `InternalError`，均不外抛。
- **像素错误**：`valid()==false` 的 plan → `NotPrepared`；输入通道非有限（NaN/±Inf）
  → `InvalidInput`，像素不变（CaptRAW 安全差异：ART 会传播 NaN 或经 FCLIP/LIM 折叠）；
  有限输入经矩阵/表计算溢出为非有限 → `NonFiniteResult`，单像素函数不改像素。
  单像素函数全部先算局部量、仅 `Ok` 时写回 `r/g/b`。tile 函数：先校验 plan/layout
  （空指针或 `stride<width`/尺寸溢出 → `InvalidArgument`；空 tile → `Ok`），并在任何
  写入前预扫描全部输入有限性（非有限 → `InvalidInput`，tile 完全不变）；`NonFiniteResult`
  时之前像素可能已写入，调用方必须丢弃输出 tile。`stride==0` 表示紧致 `width`，行间
  padding 不读写，支持 in-place。单线程。
- **未包含/限制**：无 ICCStore/ICC profile 解析或工作空间自动选择（矩阵与 ProPhoto 标志
  由调用者提供）；无 ColorTemp/全局 WB；无 DNG 容器解析或内嵌 DCP 提取（只消费调用者提供
  的 `DcpMetadata`）、DCPStore/缓存；不合成
  Adobe 默认 `ProfileToneCurve`（仅使用 tag 50940 数据）；无 OpenMP/SIMD；无 ART 运行时
  像素/渲染 oracle。与 ART 的差异仅在显式状态错误/非有限拒绝：合法输入上的矩阵方向、
  路径选择、开销、裁剪顺序与公式按固定 ART commit 保留。

### 测试与验证状态

- `tests/dcp_apply_smoke.cpp` 纯合成夹具 **1220 checks / 0 failures**；覆盖：工作空间
  常量方向（`xyz_prophoto`/`prophoto_xyz`、ART `sRGB_xyz` 对）、全部状态文本；准备成功
  后的 getters/`baselineScale`/`needStep2`/`cameraToXyz` 与直接 `makeXyzCam` 一致；
  四个开关单独/组合 disable、缺失表/恒等曲线/空表/identity LookTable 的 active 语义、
  `is_identity` 标志与 points 判定；apply 快路径、HueSat 慢路径（含手工表/手算值、
  负 ProPhoto 像素跳过表、hue -60° 回绕一次、恒等表慢≈快）、preferred/forward 选择
  （快路径忽略 forward、慢路径用 forward、仅 look 开关也请求 forward、preferred 1/2 与
  0/3/42/-1 自动插值、温度端点、0xFFFF 哨兵 data2/ColorMatrix2 回退）；step2 的
  baseline-only 快路径不裁剪、tone-only 手算（线性 0.5、LIM/中间通道保色相）、
  baseline+tone 顺序、LookTable-only 手算 FCLIP(65535.5)/HSV/表/CLIP01/hue 回绕、
  Look→Tone 顺序敏感性、非 ProPhoto 工作空间矩阵往返与非线性 tone、ProPhoto 标志
  跳过 step2 转换、恒等 LookTable 触发慢路径而快路径位精确；prepare 错误矩阵
  （缺失/零/NaN/Inf/奇异 ColorMatrix1、WB/pre_mul/cam_wb/工作空间矩阵、HueSat/Look
  维度/尺寸/NaN/Inf、data2 仅在使用时校验、tone 曲线各类畸形与全 x==y 快捷接受、
  baseline NaN/Inf/溢出/下溢、dual 温度 NaN/负数/Inf ColorMatrix2、preferred 绕过）、
  每个错误都不改已有有效 plan 且新 plan 保持 invalid；`applyComplete` = 两步串联、
  plan 多次复用/复制/移动一致（移动后源对象复位为未准备，像素/tile 调用返回
  `NotPrepared` 且不写输出；自移动 no-op）、pixel 非法输入不改像素、有限溢出
  `NonFiniteResult`、三种 tile 与单像素一致（紧致/带 padding、padding 不变）、空 tile、
  非法 layout、tile 布局要求 `height * stride` 可表示（较末行末端条件更保守的
  overflow-safe 规则，`width=1,height=2,stride=2^63` 被拒）、tile 中任何非有限样本
  拒绝且零写入、tile 溢出 `NonFiniteResult`；HueSat-only profile
  `needStep2=false` 时 step2 是空操作而 complete 仍应用 HueSat。期望来自手算、
  测试内独立双精度参考（`ref::`）及已另行测试的 `dcp_color`/`dcp_tables` 公共原语，
  **不是** ART 像素 oracle。
- 可选真实 DCP sanity：用固定 ART 解压树 `data/dcpprofiles` 的全部 **160 个 `.dcp`**
  以合成 WB/相机矩阵/ProPhoto 工作空间调用 `prepareDcpApply` 与 5 个探针像素的
  `applyComplete`：**160 parsed / 160 prepared / 160 applied**（带扫描 1700 checks /
  0 failures）。只证明不改写这些真实表/曲线时的健壮性（解析、建表、LUT、矩阵、像素
  无崩溃/无 NaN、状态 Ok），不证明与 ART 渲染像素一致。
- 2026-12-20 Windows x64 MSVC 14.44 + CMake/Ninja，`BUILD_SHARED_LIBS=OFF` 与 `ON`
  两套各 **8/8 CTest** 通过（新增 `captraw_dcp_apply_smoke`），`/W4 /permissive-`
  **0 warnings**；POSIX 未验证。Round 7 的 clang-cl 静态无 ASan/静态 ASan/共享 ASan
  三套各 8/8（P3 修复前快照）；P3 后 clang-cl 单编 dcp_apply 源/测试无警告，未重跑
  全套 ASan。未做 ART 运行时/ICCStore 真实 ICC profile 对照。固定 ART 的 4 个上游来源文件（`src/engine/dcp.cc`、`dcp.h`、
  `iccstore.cc`、`iccmatrices.h`）SHA-256 已用 `scripts/art-imports.mjs validate
  --upstream-root` 核对，清单条目 `id: "dcp-apply"`（见
  [docs/ART-IMPORTS.json](../docs/ART-IMPORTS.json)）。

## ART 直接导入出处、许可证与改动摘要

- **上游**：[`artraweditor/ART`](https://github.com/artraweditor/ART) 固定提交
  `1e0e12c62e4f329d30bb5624d62a23a663ffbe6b`；本次核对用 tarball SHA-256
  `cee0ccf71e10e13c195e7ab3fb426564ba051bbaaa39ad43e6ed4d0e997a1855`。
- **原文件**：`src/engine/dcp.cc`（`DCPMetadata` 约 423–716 行；
  `calibrationIlluminantToTemperature` 约 183–269 行；`DCPProfile` 构造函数的元数据
  读取部分约 762–1197 行）与 `src/engine/dcp.h`（`DCPProfile::HsbModify`、`Illuminants`
  等声明）。原文件头为 RawTherapee，`Copyright (c) 2012 Oliver Duis
  <www.oliverduis.de>`，GPL-3.0-or-later；新源文件保留原版权/许可正文，并追加
  `SPDX-License-Identifier: GPL-3.0-or-later`、`Copyright (C) 2026 CaptRAW Contributors`
  和 Adapted from 说明。
- **本地文件**：`include/captraw/dcp_metadata.hpp`（API 与结构声明）、
  `src/dcp_metadata.cpp`（解析实现）为 ART 派生的精简改写；`tests/dcp_metadata_smoke.cpp`
  为 CaptRAW 自写的自包含测试，不含 ART 测试代码。
- **主要改写**：把 `DCPMetadata` 的 `FILE*` 顺序读写/`fseek` 解析器改写为纯内存、
  带完整边界/溢出校验的 TIFF 读取器（`ByteReader`/`DcpParser`）；把 `DCPProfile` 构造器
  的标签读取改为 `parseDcpMetadata()` 与自有 POD/容器结构；保留
  `calibrationIlluminantToTemperature()` 的固定温度表和 `will_interpolate` 的元数据
  判断逻辑；删除 `FILE*`/Glib/`Glib::ustring`、ART 全局 `settings`/日志、异常宽放
  （类型不符返回 0、零 count 当 1）、`DCPStore`/路径缓存、dcamprof `hue_interpolate`、
  `DiagonalCurve`/`AdobeToneCurve` 构建与全部 `apply`/step2 渲染代码；未导入 Adobe
  默认曲线数组（这些色相插值/曲线/查表/曝光应用代码在第二个导入记录 `dcp-tables` 中
  另行精简导入，见下）。改写幅度大，不是逐字复制。
- **第二个导入记录 `dcp-tables`**（`docs/ART-IMPORTS.json`，日期 2026-12-20，
  `GPL-3.0-or-later`）：本地文件为 `lib/include/captraw/dcp_tables.hpp` 与
  `lib/src/dcp_tables.cpp`，`tests/dcp_tables_smoke.cpp` 为 CaptRAW 自写测试不列入
  `localPaths`。上游来源（9 个文件及固定归档原始字节的 SHA-256；校验器已在
  `--upstream-root` 下核对全部摘要，JSON manifest 中为完整 64 位十六进制）：

  | 上游路径 | SHA-256 |
  |---|---|
  | `src/engine/LUT.h` | `f407f4229231b96edb5ed9ba7a73436af1af0d73f9381a542a52f818458dabec` |
  | `src/engine/color.cc` | `2e5fb95d6565b828f7611cfae1eea937eb41c8ee6111751b8fd960c2471ada00` |
  | `src/engine/color.h` | `434a1d63a9ced3aae1700a08f9545d642ded6bcc94f606c9e1bfda55bdb7db76` |
  | `src/engine/curves.cc` | `e97fd99fb0e40c4a09c3302316cb3f10844c7616d5a19027c160fc44434c7ad6` |
  | `src/engine/curves.h` | `f5915e5e8efd248c6afbf7d0d9dba5e2c0e062054fd145a8a839ac4a1a7c029c` |
  | `src/engine/dcp.cc` | `163a5fe6d70fec543637e7c9c66d1b9507f653a87fc8ed4a11c5f29b76c7806f` |
  | `src/engine/diagonalcurves.cc` | `2d7a81edaa7930f2fbeac7011aaf4ac462b3e0c050e3ad5e7395e2f57753ca7b` |
  | `src/engine/rt_math.h` | `f1f5433b4bea7101998b339a6e43867f1a0452eeaef71c50b82413ac004fe248` |
  | `src/utils/curvetypes.h` | `29acb76acfe97ebd324c5344ae630f2508c8655e082b3b0d65c9931a91669bc3` |

  本地文件保留了 RawTherapee/ART 原作者版权（Gabor Horvath 2004–2010、
  Jan Rinze Peterzon 2011、Oliver Duis 2012、dcamprof 的 Anders Torger 2015）、GPL
  正文并追加 SPDX、CaptRAW 版权和 `Adapted from ART ... at commit ...` 说明。
- **第二个切片的主要改写**：只取 `DCPProfile::makeHueSatMap`/`hsdApply`/`step2ApplyTile`
  及构造器中的表几何、`hue_interpolate`、`rgb2hsvdcp`/`hsv2rgbdcp`、sRGB gamma 表构造、
  `DiagonalCurve` 的样条/线性/恒等求值、`AdobeToneCurve::Apply`/`RGBTone` 与
  `ToneCurve::Set` 的 LUT 填充、`LUTf` float 索引语义和 `LIM` 顺序，重构为
  `captraw::dcp` 下的纯函数与 `AdobeToneCurve` 类；删除 `DCPProfile`/`ApplyState`/
  `ColorTemp`/`Imagefloat`/`ICCStore`、相机/XYZ/ProPhoto/工作空间/ICC 矩阵、
  ART 全局 `settings`/日志、OpenMP、`DCPStore`、全局 LUT 表和嵌入的 Adobe Camera Raw
  默认曲线；sRGB 表改为按需计算，畸形元数据改为状态码拒绝；未导入 ART 测试代码。
- **第三、第四个导入记录 `colortemp` 与 `dcp-color`**（`docs/ART-IMPORTS.json`，日期
  2026-12-20，`GPL-3.0-or-later`）：本地源码分别为
  `lib/include/captraw/colortemp.hpp`/`lib/src/colortemp.cpp` 与
  `lib/include/captraw/dcp_color.hpp`/`lib/src/dcp_color.cpp`（对应 CaptRAW 自写测试
  不列入 `localPaths`）。`colortemp` 上游为 `src/engine/colortemp.h`、`colortemp.cc`、
  `iccmatrices.h`（仅 `sRGBd65_xyz`）；`dcp-color` 上游为 `src/engine/dcp.cc`、`dcp.h`、
  `iccmatrices.h`（`xyz_sRGB`、`prophoto_xyz`、`xyz_prophoto`）与
  `src/engine/rawimagesource.cc`（`inverse33` 算术）。保留上游版权/GPL 声明并追加
  CaptRAW 版权、SPDX 与 `Adapted from ART ...` 来源头；改写摘要见上文两个模块节与
  manifest 的 `adaptation`，逐文件 SHA-256 以 manifest 为准。
- **第五个导入记录 `dcp-apply`**（`docs/ART-IMPORTS.json`，日期 2026-12-20，
  `GPL-3.0-or-later`）：本地源码为 `lib/include/captraw/dcp_apply.hpp` 与
  `lib/src/dcp_apply.cpp`（`tests/dcp_apply_smoke.cpp` 为 CaptRAW 自写测试，不列入
  `localPaths`）。上游来源为 `src/engine/dcp.cc`（`DCPProfile::apply`、
  `setStep2ApplyState`、`step2ApplyTile`、`ApplyState::Data`、`needStep2` 与构造器中
  prepared 状态）、`src/engine/dcp.h`（`ApplyState`/成员默认）、
  `src/engine/iccstore.cc`（`workingSpaceMatrix`/`workingSpaceInverseMatrix`、
  `wprofiles`/`iwprofiles`/`wpnames` 与 `loadWorkingSpaces` 的方向）、
  `src/engine/iccmatrices.h`（`sRGB_xyz` 等；另三个常量经 `dcp_color.hpp` 使用）。
  保留上游版权/GPL 声明并追加 CaptRAW 版权、SPDX 与 `Adapted from ART ...` 来源头；
  改写摘要见上文 `captraw_dcp_apply` 节与 manifest 的 `adaptation`，逐文件 SHA-256
  以 manifest 为准。
- **第六个导入记录 `softlight`**（`docs/ART-IMPORTS.json`，日期 2026-12-20，
  `GPL-3.0-or-later`）：本地源码为 `lib/include/captraw/softlight.hpp` 与
  `lib/src/softlight.cpp`（`tests/softlight_smoke.cpp` 为 CaptRAW 自写测试，不列入
  `localPaths`）。上游来源为 `src/engine/ipsoftlight.cc`（Pegtop soft-light 混合、
  65536 项逐次调用输出 LUT、逐通道 apply 与 HDR 原值规则）、`src/engine/color.h`/
  `color.cc`（gamma2/igamma2 公式与乘以 65535.f 的 sRGB gamma 表）、`src/engine/LUT.h`
  （float index 插值/裁剪语义与默认双端 clip）、`src/engine/rt_math.h`（`intp` 与
  `MAXVALF`）。保留 RawTherapee/ART 版权与 GPL 声明，并加 CaptRAW 版权、SPDX 与
  `Adapted from ART ...` 来源头；去掉 ImProcFunctions/Imagefloat/参数对象/OpenMP/
  全局 Color 表，改为显式 strength 与紧致 RGB float 缓冲，返回 `SoftLightStatus`。
  尚未注册为 kernel 动态模块。
- **第七个导入记录 `channel-mixer`**（`docs/ART-IMPORTS.json`，日期 2026-12-20，
  `GPL-3.0-or-later`）：本地源码为 `lib/include/captraw/chmixer.hpp` 与
  `lib/src/chmixer.cpp`（`tests/chmixer_smoke.cpp` 为 CaptRAW 自写测试，不列入
  `localPaths`）。上游来源为 `src/engine/ipchmixer.cc`（通道混合矩阵与像素应用）、
  `src/engine/coord.h`/`coord.cc`（`CoordD`/`PolarCoord` 极坐标转换与加法）、
  `src/engine/linalgebra.h`（`Mat33`/`Vec3f`、逆矩阵阈值、点积）、
  `src/engine/rt_math.h`（`RT_PI`）。保留上游版权与 GPL 声明，并加 CaptRAW 版权、
  SPDX 与 `Adapted from ART ...` 来源头；去掉 ICCStore/GUI/OpenMP/Imagefloat，改为
  显式工作空间矩阵、POD 参数与状态返回，增加参数边界/非有限输入校验。该静态数学库
  不链接内核 ABI；CaptRAW 自写的第五个模块适配层见下文，不列入 `localPaths`。
- **第八个导入记录 `blackwhite-mixer`**（`docs/ART-IMPORTS.json`，日期 2026-12-20，
  `GPL-3.0-or-later`）：本地源码为 `lib/include/captraw/blackwhite.hpp` 与
  `lib/src/blackwhite.cpp`（`tests/blackwhite_smoke.cpp` 为 CaptRAW 自写测试，不列入
  `localPaths`）。上游来源为 `src/engine/ipbw.cc`（`computeBWMixerConstants` 的 11 个
  mixer 预设、9 个彩色滤镜、RGB-Abs/ROYGCBPM-Abs `kcorec`、和值夹取、逐句滤镜归一化、
  `rrm/ggm/bbm`、`filcor`，以及无 gamma/无色偏 RGB 混合循环）。保留 ART 版权与 GPL
  声明，并加 CaptRAW 版权、SPDX 与 `Adapted from ART ...` 来源头；去掉 `Glib::ustring`/
  `unordered_map` 为 `string_view`/固定表、`procparams`/`Imagefloat` 为显式参数与 float
  引用，移除 GUI/OpenMP/SIMD。**有意不包含** gamma LUT 与 colorCast 分支（依赖 ART
  `pow_F`/SLEEF、DiagonalCurve/FlatCurve/filmcurve/satcurve、`hsl2yuv`），因此只提供
  零 gamma、非正 colorCast 的 RGB 混合路径；显式拒绝非有限输入、mixer 超出 [-100,200]
  或非法常量，失败不写出。没有 ART 运行时 oracle：7 组冻结常数/像素来自独立 numpy
  float32 复算（保留上游滤镜归一化逐句更新变量导致后续分母使用新值的顺序）；尚未注册为
  动态模块，也未覆盖 gamma/colorCast 或真实 ART 对照。
- **第九个导入记录 `saturation-vibrance`**（`docs/ART-IMPORTS.json`，日期 2026-12-20，`GPL-3.0-or-later`）：本地源码为 `lib/include/captraw/saturation.hpp`、`lib/src/saturation.cpp`；上游来源 `src/engine/ipsaturation.cc`（SHA `01b325ae…37a1`）与 `src/engine/color.h` 的亮度矩阵行（SHA `434a1d63…db76`）。重构为 `captraw::sat::apply(r,g,b,luminanceRow,Settings{saturation,vibrance})`：ART 0..65535 工作标度、工作空间亮度行、色差、`vibrance` 因子 `1-v/1000`、阈值 `2^-16` 以上 `sign*|d/65535|^v*65535`、饱和度因子 `1+s/100`、最终噪声下界与 float 运算顺序；移除 ICCStore/Imagefloat/OpenMP/procparams，显式有限性校验，失败输出不变。`std::pow` 替代 `pow_F`，因此**不是 ART 位精确 pixel oracle**；`tests/saturation_smoke.cpp` 为 CaptRAW 自写测试（47 checks），不列入 localPaths；未注册为 DSO、未接 Core/GPU。
- **清单与校验**：截至 2026-12-20，`docs/ART-IMPORTS.json` 登记 **9 imports / 18 local
  files / 35 upstream files**（`dcp-metadata`、`dcp-tables`、`colortemp`、`dcp-color`、
  `dcp-apply`、`softlight`、`channel-mixer`、`blackwhite-mixer`、`saturation-vibrance`）。已用真实解压的固定 ART
  上游树核对全部 **35 个上游文件 SHA-256 通过**；
  校验工具为
  `scripts/art-imports.mjs`，规则与记录说明见
  [docs/ART-IMPORTS.md](../docs/ART-IMPORTS.md)。本文只摘要，不替代 manifest。
- **许可**：本地模块与测试为 GPL-3.0-or-later。对外分发含该派生代码的二进制/源码时，
  应同时遵守 GPL（保留版权与许可声明、提供对应源码等），并按项目既有发布物要求携带
  ART `LICENSE.txt`、`AUTHORS.txt` 等上游许可资产；随包 DCP 各有自己的版权字段，不从
  本解析模块的许可推断它们的再分发许可。

## 动态模块加载

实现位于 `include/captraw/module_loader.h` 与 `src/module_loader.cpp`。以下描述代码
契约；2026-12-20 已在 Windows MSVC 的静态与共享内核两种配置、以及 WSL2 Ubuntu GCC 15
静态与共享配置编译并通过 CTest；macOS 路径未验证。

- **入口约定**：模块用 `extern "C"` 导出符号 `captraw_module_query_v1`
  （`CAPTRAW_MODULE_EXPORT`、`noexcept`），签名为
  `const captraw_module_descriptor *captraw_module_query_v1(void)`。入口返回模块
  所有的只读静态描述符：`manifest`、`operators` 指针和 `operator_count`。算子表
  连续；没有算子时 `operators == NULL` 且计数为 0。加载器调用一次并把 manifest
  与表指针复制进句柄；字符串、算子描述符、回调状态仍借自模块，必须与模块同寿命。
  示例 `tests/module_demo.cpp` 注册 CPU 算子 `captraw.example.double` 1.0.0
  （RGB32F→RGB32F、零 halo、`out.rgb = in.rgb * 2.0f`、不接受非零参数），只通过
  公共 ABI 调用 `captraw_roi_map_input`、`captraw_buffer_validate` 与
  `captraw_cancel_requested`，不引用内核私有符号。
- **显式路径与平台调用**：`captraw_module_load(path, expected_identity, &handle)`
  只接受非空 UTF-8 文件路径，并要求路径含目录分隔符（POSIX `/`；Windows `/` 或
  `\`）。裸文件名返回 `INVALID_ARGUMENT`，因此不会触发 PATH 或当前目录的库搜索；
  带分隔符的相对路径按该文件路径解析。POSIX 调用
  `dlopen(path, RTLD_NOW | RTLD_LOCAL)`。Windows 用
  `MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, ...)` 转为 UTF-16。
  `load_native_library` 入口用最小 RAII error-mode guard 调用
  `SetThreadErrorMode(SEM_FAILCRITICALERRORS | SEM_NOOPENFILEERRORBOX)`，覆盖
  `GetFullPathNameW`、`GetFileAttributesW` 与 `LoadLibraryExW` 的整个文件系统
  探测/加载区间，所有返回路径（含异常）恢复先前线程错误模式；若设置失败则直接
  返回 `LOAD_FAILED`。`GetLastError` 在 guard 恢复前被捕获，用于缺失文件错误分类。
  路径经 `GetFullPathNameW` 解析为完整路径（`LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR`
  要求）后调用
  `LoadLibraryExW(full_path, NULL, LOAD_LIBRARY_SEARCH_DLL_LOAD_DIR | LOAD_LIBRARY_SEARCH_SYSTEM32)`：
  依赖只从模块所在目录与 System32（供系统/运行时 DLL）解析，不搜索应用目录、
  用户添加目录或旧式当前目录/PATH。错误模式 guard 保证畸形非 DLL 文件及文件系统
  探测只返回错误而不弹 Windows hard-error 对话框（无交互 desktop 的 CTest/服务
  进程曾因此在 `LoadLibraryExW` 挂起；离线共享/未就绪可移动介质路径本身仅静态
  推演，未在无响应设备上实跑）。若限制搜索 flags 不可用或调用失败，**不回退**到
  `LoadLibraryW` 或旧搜索标志，直接返回失败。
- **校验与失败清理**：解析入口并调用后，先用 `captraw_module_manifest_validate`
  检查 manifest 字段与 ABI（major 必须等于内核，minor 不得高于内核；patch 不参与
  兼容性判断），再要求 `manifest.id` 与预期 id 逐字节相等、`manifest.version` 的
  major/minor/patch 与预期完全相同；随后检查算子表非空一致，并对每个
  `captraw_operator_descriptor_validate`。任何一步失败都由 RAII guard 调用
  `dlclose`/`FreeLibrary` 卸库并返回错误。状态类型为
  `captraw_module_load_status`：`OK`、`INVALID_ARGUMENT`、`NOT_FOUND`、
  `LOAD_FAILED`、`MISSING_ENTRY`、`INVALID_DESCRIPTOR`、`ABI_MISMATCH`、
  `IDENTITY_MISMATCH`、`INVALID_OPERATOR`、`ALLOCATION_FAILED`、`INTERNAL`。
  `captraw_module_load_error_message` 对已知和未知值均返回静态非 NULL 文本；
  失败时 `*out_handle` 总被清为 NULL。底层 `dlerror`/`GetLastError` 原文不对外
  导出。
- **成功、执行与卸载**：`captraw_module_handle_descriptor(handle)` 返回句柄内的
  只读 `captraw_module_descriptor`（NULL 入参返回 NULL），其中的 `operators[i]`
  可直接传给公开的 `captraw_execute_serial`。`captraw_module_unload(&handle)`
  幂等且空安全：`NULL` 参数、`*handle == NULL`、成功卸载后的重复调用都是空操作；
  它先把调用者的句柄置 NULL，再释放句柄并调用 `dlclose`/`FreeLibrary`。入口调用、
  Win32 路径转换与分配等均有异常捕获，不让 C++ 异常越过边界。
- **重复加载与失效**：加载器没有全局注册表或额外引用计数，仅依赖 OS 原生引用
  计数。同一路径成功加载两次得到两个独立句柄，各自持有一次原生引用，必须分别
  卸载；不同路径指向同一二进制时，OS 可能让它们共享模块与引用计数。最后一次
  原生引用释放后，manifest 字符串、算子描述符、回调状态及所有借用指针都失效；
  调用者必须确保卸载时无在飞执行，且不保留或使用已失效指针。加载器不检测
  use-after-unload。
- **仍未做的限制**：只接受调用者给出的显式可信路径，不做制品 SHA-256、来源清单
  或签名校验，也不提供沙箱（模块拥有宿主进程权限）；尚未实现锁文件/manifest
  驱动的依赖解析或搜索；不按算子/后端需求自动选择或回退 provider，由 Core 决定；
  不核对算子声明的 backend 是否在 `manifest.backend_mask` 中，也不缓存或按路径
  去重；句柄使用/卸载的并发同步由调用者负责。POSIX 的间接依赖仍由系统动态链接器
  按模块自身的 RPATH/RUNPATH 等解析。Windows 需要系统支持
  `LOAD_LIBRARY_SEARCH_*` flags，旧系统不支持时加载失败且无回退。

## 曝光增益模块（`captraw_exposure_module`）

`modules/exposure/exposure_module.cpp` 构建为始终启用的 `SHARED` 目标
`captraw_exposure_module`（无前缀：Windows `.dll`、Linux `.so`、macOS `.dylib`），
并链接公共 `captraw_kernel`。它只包含公共头（`captraw/module_loader.h`）并调用公开
ABI（`captraw_buffer_validate`、`captraw_roi_map_input`、
`captraw_cancel_requested`），不引用内核私有头/状态，`operator.state == NULL`；导出
约定入口 `captraw_module_query_v1`（`CAPTRAW_MODULE_EXPORT`、`noexcept`）。静态内核
配置下模块自带所调用公共函数的副本，`BUILD_SHARED_LIBS=ON` 下导入
`captraw_kernel` 的公共符号。它只验证 CPU 数学与模块 ABI/执行路径，**未验证与 ART
像素一致**（ART oracle 待 macOS）。

- manifest：id `captraw.modules.exposure`，版本 1.0.0，ABI 版本取构建时的
  `CAPTRAW_KERNEL_ABI_*`，`backend_mask = CAPTRAW_BACKEND_FLAG_CPU`，license
  `GPL-3.0-or-later`，origin `CaptRAW Contributors`。
- 算子：id `captraw.exposure`，版本 1.0.0，后端 `CAPTRAW_BACKEND_CPU`，输入/输出均为
  `CAPTRAW_PIXEL_FORMAT_RGB32F_LINEAR`，零 halo。映射回调通过 `captraw_roi_map_input`
  返回 `clip(output_roi, [0,input_width) × [0,input_height))` 的规范映射，halo 恒为
  `{0,0,0,0}`；`output_roi` 为空时映射为空；NULL 出参/入参或非正输入尺寸等错误返回
  `INVALID_ARGUMENT` 并清零非 NULL 出参（NULL 出参本身无操作）。
- 参数：`params_size == 0` 表示恒等（EV = 0，因子 1；忽略 `params` 指针），与
  `captraw_execute_options` 的零初始化默认一致；否则要求 `params != NULL` 且
  `params_size == 4`，`params` 指向单个本机 IEEE-754 32 位 float `ev`（等价 POD
  `struct { float ev; }`）。实现用 `memcpy` 按字节复制，不要求参数指针对齐。`ev` 必须
  是有限值且 `-16.0f <= ev <= 16.0f`（含边界）；NaN、±Inf、越界值、错误 size 或
  NULL 参数在直接调用 `execute` 时、写任何输出像素前返回 `INVALID_ARGUMENT`。
  该参数校验位于 `exposure_execute` 内、空 ROI 判断之前；经 `captraw_execute_serial`
  且输出 ROI 为空或映射输入 ROI 为空时，执行器短路返回 `OK` 且不调用 `execute`，
  因此不会校验 EV/size（`params == NULL && params_size != 0` 仍由执行器在短路前
  返回 `INVALID_ARGUMENT`）。直接调用 `execute` 时空 ROI 配 NaN、错误 size 或 NULL
  参数仍返回 `INVALID_ARGUMENT`。
- 数学：因子 `exp2((double)ev)` 在双精度计算，每通道
  `out = (float)((double)in * factor)` 只舍入一次到 float；整数 EV 下逐位等于
  `std::ldexp(in, (int)ev)` 的参考结果。不做截断/裁剪/归一化：有限 HDR 值（例如
  1000）在 +1 EV 下保留为 2000 等大于 1.0 的结果；不额外检查输入像素，NaN/Inf 输入
  按 IEEE-754 传播（smoke 覆盖：NaN 输入保持 NaN、±Inf 输入乘正有限因子保持同号
  Inf、`±FLT_MAX` 在 +1 EV 下溢出为同号 Inf）。
- 布局与执行：只读取输入、只写输出中位于映射输入 ROI 内的像素；对独立缓冲区输入
  内容保持不变，输出 ROI 外像素与行填充字节不修改。按 `BufferView.row_stride_bytes`
  逐行寻址输入与输出（支持不同的带填充 stride 与带 x/y 偏移的 ROI）；输入小于输出
  时只处理映射到输入边界内的区域（与内置 brightness 的小输入大输出语义一致）。
- 校验/错误：`execute` 对 NULL 请求或 NULL 输入/输出视图返回 `INVALID_ARGUMENT`；
  data 为空、非正尺寸、reserved 非零、size 溢出/不足、步幅不足/非 4 倍数、data 未
  对齐的视图沿用 `captraw_buffer_validate` 的 `INVALID_BUFFER`；未知格式返回
  `UNSUPPORTED_FORMAT`，有效但非 RGB32F_LINEAR 的格式返回 `UNSUPPORTED_FORMAT`；
  非零（含负）halo、无效/越界 ROI、`input_roi` 不被 `output_roi` 包含返回
  `INVALID_ARGUMENT`。经 `captraw_execute_serial` 调用时同样的视图/格式/ROI/选项
  错误由执行器先行返回；空输出 ROI 或无映射输入在无取消时返回 `OK`、不写输出且
  不调用 `execute`（因此跳过上文的算子内参数校验；执行器级参数检查仍生效）。
  直接调用 `execute` 时先校验参数，再判空 ROI。
  执行器不保证失败或取消回滚。
- 取消：每行处理前调用 `captraw_cancel_requested(request->cancel)`，请求时返回
  `CAPTRAW_ERR_CANCELLED`，已写行不回滚。执行器另在入口、映射后和 `execute` 返回后
  检查；测试断言一次成功的完整执行共 `rows + 3` 次轮询（3 次来自执行器）。

## Adobe 色调曲线模块（`captraw_tonecurve_module`）

`modules/tonecurve/tonecurve_module.cpp` 构建为始终启用的 `SHARED` 目标
`captraw_tonecurve_module`（无前缀：Windows `.dll`、Linux `.so`、macOS `.dylib`），
链接公共 `captraw_kernel` 与始终静态的 ART 派生 `captraw_dcp_tables`（传递链接
`captraw_dcp_metadata`）。模块源码为 CaptRAW 自写，只包含公共 ABI 头
`captraw/module_loader.h` 与 C++17 头 `captraw/dcp_tables.hpp`，不引用内核私有头/状态；
无全局可变状态、不创建线程、不做文件/ICC I/O。`captraw_dcp_tables` 的
`AdobeToneCurve` 数学未作修改；模块只是把调用方参数转成
`captraw::dcp::DcpToneCurve`，每 `execute` 构建一次 LUT 并对 ROI 像素调用 `apply`。
静态内核配置下模块自带所调用公共 ABI 函数的副本；`BUILD_SHARED_LIBS=ON` 下模块导入
内核公共符号，ART 派生静态库仍被链接进模块；Windows 两套配置的模块 DLL 导出表都只
有 `captraw_module_query_v1`（已用 `dumpbin /exports` 检查）。**未验证与 ART 完整
渲染的像素一致性**（无 ART 运行时/oracle）。

- manifest：id `captraw.modules.tonecurve`，版本 1.0.0，ABI 版本取构建时的
  `CAPTRAW_KERNEL_ABI_MAJOR/MINOR/PATCH`，`backend_mask = CAPTRAW_BACKEND_FLAG_CPU`，
  license `GPL-3.0-or-later`（因链接/使用 ART 派生数学），origin
  `CaptRAW Contributors`。
- 算子：id `captraw.tonecurve`，版本 1.0.0，后端 `CAPTRAW_BACKEND_CPU`，输入/输出均为
  `CAPTRAW_PIXEL_FORMAT_RGB32F_LINEAR`（ART DCP 0..65535 float 标度），零 halo，
  `state == NULL`。映射回调与曝光模块同风格：经 `captraw_roi_map_input` 返回
  `clip(output_roi, [0,input_width) × [0,input_height))` 与 `{0,0,0,0}` halo；NULL
  出参/入参或非正输入尺寸等错误返回 `INVALID_ARGUMENT` 并清零非 NULL 出参。

### 参数二进制契约（小端、跨进程稳定、无未对齐读取）

- `params_size == 0`：恒等模式，`params` 指针被忽略（可为 NULL 或任意非 NULL）。
  逐像素按位复制输入到输出，**不做任何裁剪或算术**（ART 恒等曲线的 `AdobeToneCurve`
  `ready()==false`，`apply()` 为空操作）；负值、>65535、±Inf、NaN payload、符号零
  全部位级保留。
- `params_size != 0`：`params != NULL`，载荷必须恰好为一个 16 字节头后跟
  `point_count` 个 16 字节点（无隐式填充、无尾随字节）；所有多字节整数与 IEEE-754
  binary64 坐标均为**小端**。实现按字节移位/`memcpy` 解码，参数指针无需对齐。

  | 偏移（字节） | 大小 | 字段 |
  |---|---|---|
  | 0 | 4 | magic `0x31505443`（字节 `'C','T','P','1'`） |
  | 4 | 2 | version = `1`（u16） |
  | 6 | 2 | flags = `0`（u16 保留，必须为 0） |
  | 8 | 4 | `point_count`（u32，合法范围 **1..65536** 含端点） |
  | 12 | 4 | reserved = `0`（u32，必须为 0） |
  | 16 | 16×N | 每个点：`x` 为 binary64 小端，随后 `y` 为 binary64 小端（与 `DcpCurvePoint`/DCP `ProfileToneCurve` 坐标同类型） |

  校验顺序：magic/version/flags/reserved → `point_count` 上下限（0 与 >65536 拒绝）→
  `params_size == 16 + point_count*16`（u64 计算无溢出）→ 读取坐标。容器错误返回
  `CAPTRAW_ERR_INVALID_ARGUMENT`，不写出任何像素。坐标的数值/结构合法性**完全交给**
  `captraw::dcp::AdobeToneCurve::build()`，模块不重复或改变 ART 语义：
  - 所有点精确满足 `x == y`（忽略 `is_identity` 标志）→ `build` 返回 `Ok` 且不建
    LUT，`apply` 空操作，模块按恒等模式逐位复制（不裁剪）。该捷径先于点数/有限性/
    范围/严格递增检查，因此单点 `(0.5,0.5)`、越界重复如 `[(2,2),(2,2),(-3,-3)]`、
    甚至 `(+inf,+inf)` 的“全 x==y”曲线均被接受为恒等空操作；两点 `[(0,0),(1,1)]`
    同样是恒等捷径而不是线性斜坡。模块测试锁定这些行为。
  - 只要存在 `x != y`，`build` 要求 `N>=2`、所有坐标有限、在 [0,1] 且 x 严格递增；
    违反时返回 `InvalidToneCurve`，模块映射为 `CAPTRAW_ERR_INVALID_ARGUMENT` 且不写
    输出。合法 N==2 为线性、N>2 为自然三次样条（ART `DiagonalCurve` 近恒等快捷路径
    仍为 `ready()==true` 并做 LIM 裁剪，与全 x==y 的恒等空操作不同）。通过结构校验后，
    若自然样条系数或 65536 项 float LUT 出现非有限值（例如 x 间距极小导致 `ypp` 或
    LUT 溢出），`build` 同样拒绝并返回 `InvalidToneCurve`（LUT 为空、不保留 NaN），
    模块映射为 `CAPTRAW_ERR_INVALID_ARGUMENT` 且不写输出。
  - LUT 每次 `execute` 构建一次（65536 个 float，约 256 KiB），随后对每个 ROI 像素调用
    `apply`；无跨调用缓存/全局状态。分配失败（`std::bad_alloc`）返回
    `CAPTRAW_ERR_ALLOCATION_FAILED`，其它意外异常映射 `CAPTRAW_ERR_INTERNAL`，均不写
    输出。
- 像素语义：非恒等曲线执行 ART `AdobeToneCurve::apply`：每通道先 `LIM` 到 [0,65535]
  （负值、NaN→0，>65535→65535），再按七个通道大小分支把最大/最小通道过 LUT（float
  索引线性插值、边界夹取），中间通道按 ART 保色相比例公式
  `g' = b' + (r' - b')*(g_old - b_old)/(r_old - b_old)` 计算。**非有限输入像素不是
  参数错误**：NaN/±Inf 按上述裁剪参与运算并写出结果，输入缓冲不被修改；恒等空参数
  保持它们原始位模式不变。

### 执行校验、布局、取消与测试

- 执行前校验与曝光模块同序：请求/NULL 视图 → `captraw_buffer_validate`（空 data、非正
  尺寸、reserved、溢出、stride/对齐/大小不足 → `INVALID_BUFFER`）→ 仅接受
  RGB32F_LINEAR（否则 `UNSUPPORTED_FORMAT`）→ ROI 有效、零 halo、位于各自 bounds 内
  （否则 `INVALID_ARGUMENT`）→ 解析/构建参数（坏参数 `INVALID_ARGUMENT`）→ 空 ROI
  返回 `OK`（不写）→ `input_roi ⊆ output_roi` 否则 `INVALID_ARGUMENT` → 视图重叠检查
  → 逐行处理。经执行器时越界请求 ROI 先被 `captraw_rect_clip_to_bounds` 裁剪；空输出
  ROI 或空映射输入 ROI 在无取消时返回 `OK` 且不调用 `execute`（跳过模块内参数校验）。
  直接调用 `execute` 时先校验参数再判空 ROI：坏参数即使配空 ROI 也返回
  `INVALID_ARGUMENT`；有效参数/空参数配空 ROI 返回 `OK` 不写输出。
- 输入/输出 stride 可不同且允许行尾 padding；只读取并只写 `input_roi` 内像素，ROI 外
  像素与 padding 字节逐位不变。完全相同的视图（同 data、size_bytes、尺寸、stride、
  format、reserved）允许原位处理并与异位结果逐位一致；两个视图声明的
  `[data, data+size_bytes)` 字节范围只要有重叠但不是完全相同视图（含同一基址不同
  stride/size_bytes），返回 `INVALID_ARGUMENT` 且不写任何字节；相邻但不重叠的视图
  允许。重叠检查对完整声明的 `size_bytes` 保守判定（末尾未用字节也算）。该检查仅在
  非空 ROI 路径执行：空输入/输出 ROI 在更早步骤返回 `OK`（零写入），即使视图范围重叠。
- 取消：每行处理前调用 `captraw_cancel_requested(request->cancel)`，返回非零即返回
  `CAPTRAW_ERR_CANCELLED`；已写行不回滚（调用方丢弃输出）。执行器另在入口、映射后、
  `execute` 返回后检查，因此一次成功完整执行共 `rows + 3` 次轮询（4 行测试为 7 次）；
  入口取消不写像素，行间取消保留此前已写行、后续行不动，执行后取消时全部行已写但状态
  为 `CANCELLED`。恒等模式同样逐行轮询。取消回调抛异常由 `captraw_cancel_requested`
  按已取消处理（直接 `execute` 与经执行器均验证）。
- 测试 `tests/tonecurve_module_smoke.cpp` 纯合成、无 gtest、无外部数据，**2357 checks**
  （每套配置运行一次，静态/共享相同）：全部经公共 C ABI（`captraw_module_load`、
  descriptor、`captraw_execute_serial` 及加载到的 `execute` 回调），不直接调用模块
  内部函数或 `AdobeToneCurve`。覆盖：错误 id/版本、加载/卸载幂等/重载、
  manifest/ABI/许可证/后端/格式/单算子/函数指针与 `state==NULL`；ROI 映射；空参数与
  全 x==y 恒等（含越界/重复/单点/`+inf` 捷径）对任意负值/HDR/NaN payload 位级不变；
  冻结 N=5 非恒等样条曲线（带非 0/1 端点）的 15 个固定像素向量（灰阶、七种通道大小
  序、负值、>65535、NaN、±Inf、全负、纯红/白/黑），期望值由独立 Python 实现（自然
  三次样条 + 65536 float LUT + float32 模拟 ART RGBTone 公式）预先算出并写死，绝对
  容差 0.25/65535，另断言中间通道保色相比例 `(g'-b')/(r'-b')==0.4`、LIM 端点与
  NaN→0；非对齐参数指针与对齐结果逐位一致；两点线性曲线与测试内独立参考及手算值
  （32767.75；46383.75/31383.75/21383.75；49151.25/16383.75/16383.75）比对；N=3
  近恒等样条仍裁剪而恒等空参数不裁剪的对照；ROI 内裁/越界裁剪/大小输入不同/不同
  input/output stride 与 padding；坏参数（NULL 非零 size、magic/version/flags/
  reserved、count 0/65537/0xFFFFFFFF、全部短 header、截断/多字节/数量与 size 不符、
  单点/递减/重复 x/越界/NaN/Inf/非严格递增等畸形非恒等曲线）均 `INVALID_ARGUMENT`
  且输出逐位不变、之后有效参数恢复；count 上界 65536 点曲线可执行；坏 view/格式/ROI/
  空与不相交 ROI；原位与部分重叠/同基址不同 stride 拒绝/相邻不重叠接受；直接
  `execute` 校验顺序与错误码；执行器空 ROI 短路跳过坏曲线参数；取消精确轮询次数、
  入口/首行/行间/执行后取消的部分写出、空 ROI 取消优先、恒等取消、取消回调抛异常、
  直接调用取消；MSVC `/W4 /permissive-` 静态/共享两套 0 warnings。
- 出处/许可：模块源码与测试为 CaptRAW 自写（`GPL-3.0-or-later`，`Copyright (C) 2026
  CaptRAW Contributors`）；不导入新的 ART 上游文件，而是复用已登记的 `dcp-tables`
  派生数学（`captraw::dcp::AdobeToneCurve`，上游 `dcp.cc`/`dcp.h`/`curves.h`/
  `curves.cc`/`diagonalcurves.cc`/`LUT.h`/`rt_math.h`/`curvetypes.h`/`color.cc`/
  `color.h` 的固定 commit 摘录，见 [docs/ART-IMPORTS.json](../docs/ART-IMPORTS.json)、
  [docs/ART-IMPORTS.md](../docs/ART-IMPORTS.md) 及上文“ART 直接导入出处、许可证与
  改动摘要”）。模块 manifest 为 `GPL-3.0-or-later`；分发含该模块的二进制时须遵守 GPL
  （保留上游版权/GPL 声明并提供对应源码）。**未验证**：ART 完整渲染像素 oracle、ART
  运行时调用本模块、POSIX 动态加载/构建、clang/ASan 下的本模块、真实 DCP 曲线驱动本
  模块的差分（冻结期望来自独立 Python 数学实现，不是 ART 输出）。

## 白平衡模块（`captraw_whitebalance_module`）

`modules/whitebalance/whitebalance_module.cpp` 构建为始终启用的 `SHARED` 目标
`captraw_whitebalance_module`（无前缀：Windows `.dll`、Linux `.so`、macOS `.dylib`），
链接公共 `captraw_kernel` 与始终静态的 ART 派生 `captraw_colortemp`。模块源码为
CaptRAW 自写，只包含公共 ABI 头 `captraw/module_loader.h` 与 C++17 头
`captraw/colortemp.hpp`，不引用内核私有头/状态；无全局可变状态、不创建线程、不做
文件/ICC I/O。`captraw_colortemp` 的数学未作修改；模块把调用方参数解码后交给
`captraw::color::ColorTemp(temperature, green, equal, "")`（带 model 的四参温度模式
构造，model 取 `""`；**不是**三 double 原始乘子构造），每 `execute` 调用一次
`getMultipliers(r, g, b)` 得到一组 RGB 乘子，再按该乘子缩放 ROI 内每个像素。静态内核
配置下模块自带所调用公共 ABI 函数的副本；`BUILD_SHARED_LIBS=ON` 下模块导入
`captraw_kernel.dll` 的公共符号，ART 派生静态库仍被链接进模块；静态配置的模块 DLL
不依赖 `captraw_kernel.dll`（`dumpbin /dependents` 实测）。Windows 两套配置的模块 DLL
导出表都只有 `captraw_module_query_v1`（`dumpbin /exports` 实测）。**未验证与 ART 完整
渲染/ART 运行时的像素一致性**，也没有真实相机白平衡参数与 ART 的差分。

- manifest：id `captraw.modules.whitebalance`，版本 1.0.0，ABI 版本取构建时的
  `CAPTRAW_KERNEL_ABI_MAJOR/MINOR/PATCH`，`backend_mask = CAPTRAW_BACKEND_FLAG_CPU`，
  license `GPL-3.0-or-later`（因链接/使用 ART 派生数学），origin
  `CaptRAW Contributors`。
- 算子：id `captraw.whitebalance`，版本 1.0.0，后端 `CAPTRAW_BACKEND_CPU`，输入/输出均为
  `CAPTRAW_PIXEL_FORMAT_RGB32F_LINEAR`，零 halo，`state == NULL`。映射回调与曝光/色调
  曲线模块同风格：经 `captraw_roi_map_input` 返回
  `clip(output_roi, [0,input_width) × [0,input_height))` 与 `{0,0,0,0}` halo；NULL
  出参/入参或非正输入尺寸等错误返回 `INVALID_ARGUMENT` 并清零非 NULL 出参。

### 参数二进制契约（小端、36 字节定长、无需对齐）

- `params_size == 0`：恒等模式，`params` 指针被忽略（可为 NULL 或任意非 NULL）。逐像素
  按位复制输入到输出，**不做任何裁剪或算术**；负值、次正规数、>65535 的 HDR、`-0`、
  ±Inf 与 NaN payload 全部位级保留。与曝光模块默认、色调曲线模块空参数/恒等捷径的既有
  契约一致。
- `params_size != 0`：`params != NULL`，载荷必须恰好为 **36 字节**（12 字节头 + 3 个
  binary64，即 12 + 24；无隐式填充、无尾随字节，精确 size 必须等于 36）。所有多字节整数
  与 IEEE-754 binary64 均为**小端**。实现按字节移位/`memcpy` 解码，参数指针无需对齐
  （smoke 用偏移 1..7 的未对齐缓冲验证与对齐结果逐位一致）。

  | 偏移（字节） | 大小 | 字段 |
  |---|---|---|
  | 0 | 4 | magic `0x31425743`（字节 `'C','W','B','1'`） |
  | 4 | 2 | version = `1`（u16） |
  | 6 | 2 | flags = `0`（u16 保留，必须为 0） |
  | 8 | 4 | reserved = `0`（u32 必须为 0） |
  | 12 | 8 | `temperature`：IEEE-754 binary64 小端，单位 K |
  | 20 | 8 | `green`：IEEE-754 binary64 小端，相对 G 增益 |
  | 28 | 8 | `equal`：IEEE-754 binary64 小端，洋红/绿均衡 |

  校验顺序：NULL/精确 size（36）→ magic/version/flags/reserved → 三个 double 的有限性
  （`std::isfinite`）。任何失败（含截断前缀、尾随字节、错 magic/version/非零
  flags/reserved、任一参数 NaN/±Inf）在写任何输出像素前返回
  `CAPTRAW_ERR_INVALID_ARGUMENT`，输出缓冲逐位不变。**有限值不在模块内做范围检查或
  clamp**：模块把有限 `(temperature, green, equal)` 原样交给
  `ColorTemp(temperature, green, equal, "")`，上游边界由 ColorTemp 自己的 clamp 规则
  决定，模块不重复或偏离：temperature → `[1500, 60000]` K、green → `[0.02, 10]`、
  equal → `[0.8, 1.5]`。因此 0、负数温度、`±1e308` 等超大有限值、次正规数均被接受并
  按上述区间 clamp（`ColorTemp::clipped()` 仅为类内部状态，ABI 不暴露）；例如
  `(1000,1,1)` 与 `(1500,1,1)` 输出逐位相同，`(70000,1,1)` 与 `(60000,1,1)` 相同，
  `(6500,1,0.5)` 与 `(6500,1,0.8)` 相同。非有限值在调用 ColorTemp **之前**被模块拒绝。
  按小端解码意味着大端编码的字节序列不会被识别为原值（例如 6500.0 的大端字节被读成
  有限小次正规数并 clamp 到 1500 K，输出与 1500 K 相同；smoke 锁定）。
  `ColorTemp` 抛出的 `std::invalid_argument` → `CAPTRAW_ERR_INVALID_ARGUMENT`；
  `std::bad_alloc` → `CAPTRAW_ERR_ALLOCATION_FAILED`；其它异常 →
  `CAPTRAW_ERR_INTERNAL`；任一错误都不写输出。
- 像素数学：每次 `execute` 用参数调用一次 `getMultipliers(r, g, b)`（温度模式下
  `g == 1` 且 `max(r, g, b) >= 1`，归一化语义见 `colortemp.hpp` 与上文 ColorTemp 节）。
  对 ROI 内每个像素的每个通道：`out = (float)((double)in * mul)`，即 double 乘法后
  **只 round-to-float 一次**，**不裁剪**。负值、绝对值超过 1 或 65535 的有限 HDR 值保留
  乘倍后的 IEEE 结果（可能上溢为 ±Inf）；`±FLT_MAX` 在乘子 >1 的通道上溢出为同号 Inf、
  在乘子 <1 的通道上保持有限；NaN/±Inf 输入**不是参数错误**，按 IEEE-754 传播（NaN
  结果只保证 `isnan`，算术路径不承诺 payload 保留）；`-0` 乘正乘子保持 `-0`。参数错误
  永远不会因输入像素是 NaN/Inf 而产生。

### 执行校验、布局、取消与测试

- 执行前校验与色调曲线模块同序：请求/NULL 输入输出视图 → `captraw_buffer_validate`
  （空 data、非正尺寸、reserved、溢出、stride/对齐/大小不足 → `INVALID_BUFFER`）→
  仅接受 RGB32F_LINEAR（否则 `UNSUPPORTED_FORMAT`）→ ROI 有效、零 halo、位于各自
  bounds 内（否则 `INVALID_ARGUMENT`）→ 解码/校验参数并计算乘子（坏参数
  `INVALID_ARGUMENT`）→ 空 ROI 返回 `OK`（不写）→ `input_roi ⊆ output_roi` 否则
  `INVALID_ARGUMENT` → 视图重叠检查 → 逐行处理。经执行器时越界请求 ROI 先被
  `captraw_rect_clip_to_bounds` 裁剪；空输出 ROI 或空映射输入 ROI 在无取消时返回 `OK`
  且不调用 `execute`（跳过模块内参数校验；执行器级 `params == NULL && params_size != 0`
  与取消检查仍优先）。直接调用 `execute` 时**先校验参数再判空 ROI**：坏参数即使配空
  ROI 也返回 `INVALID_ARGUMENT`；有效参数或空参数配空 ROI 返回 `OK` 不写输出。
- 输入/输出 stride 可不同且允许行尾 padding；只读取并只写 `input_roi` 内像素，ROI 外
  像素与 padding 字节逐位不变；输入小于输出时只处理映射到输入边界内的区域。完全相同的
  视图（同 data、size_bytes、尺寸、stride、format、reserved）允许原位处理并与异位结果
  逐位一致；两个视图声明的 `[data, data+size_bytes)` 字节范围只要有重叠但不是完全相同
  视图（含同一基址不同 stride/size_bytes），返回 `INVALID_ARGUMENT` 且不写任何字节；
  相邻但不重叠的视图允许。重叠检查对完整声明的 `size_bytes` 保守判定，且仅在非空 ROI
  路径执行（空 ROI 在更早步骤返回 `OK`，零写入）。
- 取消：每行处理前（含恒等模式）调用 `captraw_cancel_requested(request->cancel)`，返回
  非零即返回 `CAPTRAW_ERR_CANCELLED`；已写行不回滚（调用方丢弃输出）。执行器另在入口、
  映射后、`execute` 返回后检查，因此一次成功完整执行共 `rows + 3` 次轮询（4 行测试为
  7 次）；入口取消不写像素，首行取消不写，行间取消保留此前已写行、后续行不动，执行后
  取消时全部行已写但状态为 `CANCELLED`。取消回调抛异常由
  `captraw_cancel_requested` 按已取消处理（直接 `execute` 与经执行器均验证）。
- 测试 `tests/whitebalance_module_smoke.cpp` 纯合成、无 gtest、无外部数据，**2721
  checks**（每套配置运行一次，静态/共享相同）：全部经公共 C ABI
  （`captraw_module_load`、descriptor、`captraw_execute_serial` 及加载到的 `execute`
  回调），不直接调用模块内部函数或 `ColorTemp`。覆盖：错误 id/版本、加载/卸载幂等/
  重载、manifest/ABI/许可证/后端/格式/单算子/函数指针与 `state==NULL`；ROI 映射；空参数
  恒等对 `-0`/次正规/`>65535`/`±FLT_MAX`/±Inf/多种 NaN payload 位级不变；**冻结独立
  像素向量**：9 组参数（6500/1/1、3200/1/1、6500/1/1.2、6500/1.25/1、
  3200/0.85/0.9、4000/1/1、clamp temp 1000→1500、clamp temp 70000→60000、clamp equal
  0.5→0.8）下逐通道精确 float 位模式（输入与期望位模式硬编码；期望由 `colortemp_smoke.cpp`
  已冻结的独立 Python 乘子快照经 double 乘 + 单次 float 舍入离线算出，不调用被测
  `getMultipliers`），涵盖 `-0`、`-1`、HDR 1000/65536/1e30、极小值等；全部 23 个冻结
  快照 × 20 种有限值网格逐通道比对（1 ULP 容差，零符号精确）；非有限输入像素
  （NaN、±Inf、±FLT_MAX、`-0`）在 6500 与 3200 两组乘子下的硬编码位期望（含 g 通道
  乘子为 1 时 `-FLT_MAX` 保持原值、r 乘子 >1 时 ±FLT_MAX 溢出 ±Inf）；clamp 行为：
  temp/green/equal 的边界、越界、负数、`-0`、次正规、`±1e308` 均与对应边界参数输出
  逐位一致，1500/60000/equal 0.8 与冻结快照精确一致，并有温度/equal/green 方向断言；
  坏参数：NULL 非零 size、全部 1..35 字节截断前缀、尾随字节、全零缓冲、magic/version/
  flags/reserved 各错误值、三字段各自 qNaN/负 NaN/sNaN/±Inf、36 字节精确性、未对齐
  参数、大端字节解码为小端（clamp 到 1500 K），均不写输出，之后有效参数恢复；ROI 内裁/
  越界裁剪/小输入大输出/不同 input-output stride 与 padding；坏 view/格式/ROI/空与不
  相交 ROI；原位与部分重叠/同基址不同 stride 拒绝/相邻不重叠接受；直接 `execute`
  校验顺序与错误码（含参数优先于空 ROI）；执行器空 ROI 短路跳过坏参数/NaN/短参数；
  取消精确轮询次数（4 行为 7 次）、入口/首行/行间/执行后/空 ROI/恒等/回调抛异常/直接
  调用取消与部分写出；MSVC `/W4 /permissive-` 静态/共享两套 0 warnings。
- 出处/许可：模块源码与测试为 CaptRAW 自写（`GPL-3.0-or-later`，`Copyright (C) 2026
  CaptRAW Contributors`）；不导入新的 ART 上游文件，复用已登记的 `colortemp` 派生数学
  （`captraw::color::ColorTemp`，上游 `colortemp.h`/`colortemp.cc`/`iccmatrices.h` 的
  固定 commit 摘录，见 [docs/ART-IMPORTS.json](../docs/ART-IMPORTS.json)、
  [docs/ART-IMPORTS.md](../docs/ART-IMPORTS.md) 及上文“ART 直接导入出处、许可证与
  改动摘要”；该清单未改动）。模块 manifest 为 `GPL-3.0-or-later`；分发含该模块的
  二进制时须遵守 GPL（保留上游版权/GPL 声明并提供对应源码）。**未验证**：ART 完整
  渲染像素 oracle、ART 运行时调用本模块、POSIX 动态加载/构建、clang/ASan 下的本模块、
  真实相机白平衡参数驱动本模块与 ART 的差分（冻结期望来自独立 Python 数学实现，不是
  ART 输出）。

## Soft-light 模块（`captraw_softlight_module`）

- `modules/softlight/softlight_module.cpp` 是 CaptRAW 自写适配层，仅使用公共
  `captraw/module_loader.h` 与 ART 派生的 `captraw_softlight`；导出 v1 入口并注册 CPU
  算子 `captraw.softlight`（模块 manifest `captraw.modules.softlight` v1.0.0，GPL-3.0-or-later）。
- 参数契约：`params_size == 0`（params 可 NULL）为逐位恒等；`params_size == 4` 且
  params 非 NULL 时，四字节小端 IEEE-754 float 解码为 strength，必须有限且在 `[0,100]`；
  0 与空参数同为恒等。其他大小、NULL 非零、NaN/Inf/越界均返回
  `CAPTRAW_ERR_INVALID_ARGUMENT` 且不写输出（空 ROI 直接调用 execute 也先校验参数）。
- 执行：先做与既有模块相同顺序的请求/视图/格式/ROI/零 halo/bounds 校验，再校验参数，
  空 ROI 返回 OK，要求 `input_roi ⊆ output_roi` 并拒绝非同一视图的字节重叠。非空时在
  写像素前构造一次 `SoftLightCurve(strength)`（坏参数/分配失败/意外异常分别映射
  INVALID_ARGUMENT/ALLOCATION_FAILED/INTERNAL，不写输出）；随后逐行按 input/output
  各自 stride 处理 ROI 像素，只写 output 的 ROI 像素，padding 与其他像素不动；
  相同视图允许原位。每行前轮询取消（已写行不回滚），解码后像素经 `curve.apply(pixel,1)`
  后写回，调用方可通过公开 `SoftLightCurve` 复用同一曲线。
- 测试 `tests/softlight_module_smoke.cpp` 为 CaptRAW 自写、无 gtest、**125 checks**：
  实际加载 DSO，校验错误 id/版本被拒、加载/卸载幂等/重载、manifest/ABI/许可/单算子/
  `state==NULL`；ROI 映射；空参数与显式 strength 0 对负值/HDR/±Inf/NaN 位级恒等；
  坏参数（3/5 字节、±1/100.001/NaN/±Inf）与错误视图/格式/输入 ROI 未包含/非零 halo/
  部分重叠拒绝且输出不变；直接 execute 空 ROI 参数优先与空请求；冻结样本 x=123,
  strength=50 → 65.902657（容差 0.05，来自独立 Python 参考）；25/50/75/100 强度对
  4×3 带 2 float padding、ROI {1,1,2,2} 与参考库逐位对照；相同视图原位；取消轮询
  （入口、行间、全部行写完后）与部分写出。
- 来源：适配层与测试不复制 ART 源码，故不加入 `ART-IMPORTS.json` 的 `localPaths`；它链接
  已登记 `softlight` 切片的静态库（`ipsoftlight.cc`/`color.h`/`color.cc`/`LUT.h`/`rt_math.h`）。
  **未验证**：真实 ART 运行时/渲染像素 oracle、GPU 后端、宏输入压力或性能基准；仅 CPU、
  Windows MSVC/Clang-cl 与 WSL Linux GCC 15 的本地构建测试。

## ART 通道混合（`captraw_chmixer` 静态库）

- `include/captraw/chmixer.hpp` / `src/chmixer.cpp` 是固定 ART `ipchmixer.cc` 的精简重构，
  命名空间 `captraw::chmixer`，静态目标 `captraw_chmixer`（别名 `captraw::chmixer`），
  不链接内核 ABI；动态模块 `captraw_chmixer_module` 是自写适配层（见下节）。
- API：`Matrix3f`（行优先 float[3][3]）、`ChannelMixerParams`（`RgbMatrix` 默认；
  `red/green/blue[3]` 默认 1000/0/0 等，`hueTweak[3]`/`satTweak[3]` 默认 0）、
  `isValidChannelMixerParams`、`buildChannelMixerMatrix`、`applyChannelMixerRgb` 与状态描述。
- 参数边界：三组 RGB 系数与 hue/sat 微调均校验；RGB 系数允许 `[-5000,5000]`（除以
  1000 得到 -5..5），hue/sat 允许 `[-100,100]`，mode 只允许两个枚举值。非法参数返回
  `InvalidArgument` 且不修改输出；Primaries 模式的非有限工作矩阵或非有限乘积也被拒绝。
- `RgbMatrix`：直接按行取 `red/1000`、`green/1000`、`blue/1000`，不读取工作矩阵。
  `PrimariesChroma`：以 D65 xy `(0.3127, 0.3290)` 为白点，从工作矩阵提取 RGB 原色 xy，
  按 ART 的 `tweak` 对原色做极坐标旋转/缩放（hue 范围 0.075/0.1/0.075 圈，sat 范围
  0.3/0.5/0.5），分别构造成 D65 归一矩阵 `M`/`N`，返回 `N * inverse(M)`。逆矩阵行列式
  阈值 `1e-10`；若 `inverse(M)[1][1]` 为零（含奇异回退），返回恒等矩阵，保持 ART 的
  `!Minv[1][1]` 分支。该切片保留 ART 的 float 中间运算顺序与 double 极坐标转换。
- 像素应用：读入 r/g/b 后写回 `max(r*row0 + g*row1 + b*row2, 0)`（逐通道左结合），
  仅下限裁剪，无上限裁剪；NaN 会按 ART `max(a,b)` 语义传播。无 OpenMP/多线程/内存分配。
- 测试 `tests/chmixer_smoke.cpp` 为 CaptRAW 自写、无 gtest、**218 checks**：默认值与
  参数边界/非法枚举、RGB 矩阵与像素/负数裁剪/NaN 传播、Primaries 零微调恒等、全零工作
  矩阵的奇异回退、非有限矩阵/非法参数不改输出、4 组独立 numpy float32 预计算冻结矩阵
  （sRGB 混合微调、Rec.2020 极值、广色域负饱和、对角工作矩阵）与 4 个冻结像素输出
  （容差 5e-5）。校验向量是独立数学预计算，不是 ART 运行时/渲染器像素 oracle；
  未接入 Core/Shell 流水线，未做真实 ART 或 GPU 对照，未做性能/宏输入基准。

## 通道混合模块（`captraw_chmixer_module`）

- `modules/chmixer/chmixer_module.cpp` 是 CaptRAW 自写适配层，只用公共
  `captraw/module_loader.h` 与静态 `captraw_chmixer`；导出 v1 入口并注册 CPU 算子
  `captraw.chmixer`（模块 manifest `captraw.modules.chmixer` v1.0.0，`GPL-3.0-or-later`，
  origin `CaptRAW Contributors`）。无全局状态、无线程、无私有内核头。
- 小端、无对齐读取的参数契约（每次 execute 解析并构建一次矩阵，非法参数在写输出前
  返回 `CAPTRAW_ERR_INVALID_ARGUMENT`）：
  - `params_size == 0`（params 可为 NULL）：默认单位 RGB 矩阵；应用时仍执行 ART 的
    逐通道 `max(mix, 0)`，因此负值被裁剪为 0，正数/HDR 保持，NaN 传播。
  - `params_size == 40` 且 params 非 NULL：int32 mode 必须为 0，随后九个 int32
    `red[0..2], green[0..2], blue[0..2]`，每个在 `[-5000,5000]`；矩阵行 = 系数/1000。
  - `params_size == 64` 且 params 非 NULL：int32 mode 必须为 1，随后九个 row-major
    float32 有限 `rgbToXyz` 元素，再三个 int32 `hueTweak` 与三个 int32 `satTweak`，
    各在 `[-100,100]`；静态库按 ART 极坐标公式构建 primaries/chroma 矩阵。
  - 其他大小、非零大小配 NULL、错误 mode（含 40 字节 mode 1、64 字节 mode 0）、越界
    系数/微调、NaN/Inf 工作矩阵均被拒绝且不写任何输出；直接 `execute` 在空 ROI 时也先校验参数。
- 执行：使用与现有模块一致顺序的请求/视图/格式/ROI/零 halo/bounds 校验；先解析参数，
  空输出或空输入 ROI 返回 OK；要求 `input_roi ⊆ output_roi`，拒绝非同一视图的字节重叠。
  对每个 `input_roi` 像素（零 halo，输入/输出相同坐标）读取 RGB32F，调用
  `applyChannelMixerRgb` 后写入输出；仅修改 input_roi 坐标像素，padding 与 ROI 外不动；
  相同视图允许原位。每行前轮询取消（已写行不回滚），返回 `CAPTRAW_ERR_CANCELLED`。
- 测试 `tests/chmixer_module_smoke.cpp` 为 CaptRAW 自写、无 gtest、**265 checks / 0 failures**：
  真实加载 DSO、错误 id/版本 `IDENTITY_MISMATCH`、manifest/ABI/许可/单算子校验与卸载/
  重载幂等；ROI 映射矩阵；空参数负值裁剪及含 ±Inf/NaN 特殊值参考位级对照；非法
  尺寸/模式/九系数越界/工作矩阵非有限/六微调越界共 74 组载荷与 NULL 非零大小均零写入；
  40/64 字节 1×1 冻结绝对像素（RGB 输入 0.8/0.4/0.2 → 0.93/0.22/0.15 与 primaries
  0.242389873/0.0861514881/0.14837575，容差 1e-6/5e-5）；带 padding ROI 与原位；不同
  输入/输出步幅与包含 input_roi（仅该 ROI 像素改变）；错误视图/格式/halo/包含/部分重叠
  不改输出；入口/行间/执行后取消精确轮询与部分写出。
- 边界：参数向量来自独立 numpy float32 预计算或静态库派生的数学对照，**不是真实 ART
  运行时或渲染器像素 oracle**；模块尚未接入 Core/Shell 调度/GPU，未做性能或宏输入基准。

## 首个算子族链与冻结像素对照（`captraw_operator_family_smoke`）

- `tests/operator_family_smoke.cpp` 为 CaptRAW 自写、无 gtest、**87 checks / 0 failures**，
  只 include 公共 `captraw/kernel.h`，以 argv 接收五个实际模块文件并真实 `captraw_module_load`：
  `captraw.modules.exposure`（`captraw.exposure`）、`captraw.modules.chmixer`（`captraw.chmixer`）、
  `captraw.modules.whitebalance`（`captraw.whitebalance`）、`captraw.modules.softlight`
  （`captraw.softlight`）、`captraw.modules.tonecurve`（`captraw.tonecurve`）。
- 图像：4×3 RGB32F_LINEAR，行步幅 14 floats（12 RGB + 2 padding），输出 ROI
  `{1,1,2,2}`（4 个像素）；输入像素横跨 50..3000，ROI 外像素 250，padding 固定 777/888。
  CMake 显式依赖六个模块目标，CTest 传入各自 `$<TARGET_FILE:...>`。
- 五阶段串联均经 `captraw_execute_serial`（各自计划零 halo ROI 映射）：
  1. exposure EV `+0.5f`（4 字节小端 float；double `exp2` 后单次 round 到 float32）；
  2. chmixer 40 字节 RGB 矩阵（`red={1200,-100,50}`、`green={-200,900,100}`、
     `blue={25,-50,750}`，行除以 1000；其中 `(3000,100,500)` 经曝光后绿色混合为负，
     验证逐通道下限裁剪为精确 `0.0f`）；
  3. whitebalance 36 字节 `CWB1` 参数（magic `0x31425743`、version 1、flags/reserved 0，
     小端 binary64 `temperature=3200`、`green=1`、`equal=1`）；用已有独立 Python 快照乘子
     `(1.9395076977249777, 1.0, 0.37634222768505771)`，每通道 double 乘后单次 round 到
     float32、不裁剪；阶段 2 的绿色 0 保持 0。
  4. softlight strength `50.0f`（4 字节小端 float；ART gamma 表、65536 LUT 插值/裁剪、
     仅 `<=65535` 的值进入曲线，0 保持 0）。
  5. tonecurve 48 字节 `CTP1` 参数（magic `0x31505443`、version 1、flags/reserved 0、
     point_count 2，小端 binary64 两点 `(0,0.25)`、`(1,0.75)` 的线性曲线）；按 ART
     `AdobeToneCurve::apply` 做 LIM 裁剪与保色相 RGBTone 公式，LUT 参考为
     `f(v)=16383.75+0.5*v`（float 运算）；原绿色 0 经 LIM + 曲线变为约 16383.75。
- 冻结 oracle：五阶段最终/中间像素由独立 numpy float32 参考按固定公式与 ART float 运算
  顺序预计算并硬编码在测试（stage1 曝光、stage2 混合、stage3 白平衡、stage4 柔光、
  stage5 色调曲线；白平衡乘子取自独立 Python 快照，柔光含浮点表插值）；阶段 1/2/3
  容差 0.01、阶段 4 容差 0.05、阶段 5 容差 0.25 容纳 libm/表计算舍入差。最终 ROI 对照值为
  `(20913.0605, 16383.75, 16450.873)`、`(16464.6641, 16449.7891, 16387.7793)`、
  `(16495.2617, 16477.6035, 16421.2793)`、`(17115.1191, 16527.627, 16414.6426)`。
  测试同时检查每阶段 30 个 ROI 外像素/padding 保持哨兵 `-555`、输入未被修改、
  前阶段输出送入下一阶段后内容不变。
- 取消与失败：第一/第二阶段完成后，对 chmixer 以第一次轮询即取消 → 返回
  `CAPTRAW_ERR_CANCELLED`、输出全哨兵、已完成的 stage1 仍与 oracle 一致；另完成 chmixer
  得有效 stage2 后对 whitebalance 第一次轮询即取消 → `CAPTRAW_ERR_CANCELLED`、stage3
  全哨兵、stage2 仍与 oracle 一致（流水线在取消处停止）；softlight NaN strength →
  `INVALID_ARGUMENT` 且最后阶段全哨兵；tonecurve 坏 magic 容器 → `INVALID_ARGUMENT`
  且输出全哨兵。全链卸载后句柄清零。
- 边界：这是**首个算子族的数学链对照**，oracle 是独立 numpy 浮点公式而非真实 ART
  运行时、产品 Core 渲染器或真实 RAW 输出；覆盖 exposure/chmixer/whitebalance/softlight/
  tonecurve 五个 CPU 模块，未覆盖 DCP apply 链/内置 brightness、GPU、性能/内存或取消后调度器重试语义。

## DCP 署名清单（`docs/DCP-ATTRIBUTION.json`，`captraw_dcp_attribution`）

- `tools/dcp_attribution.cpp` 是 CaptRAW 自写工具（CMake 目标
  `captraw_dcp_attribution`，链接 `captraw_dcp_metadata`）；用法
  `captraw_dcp_attribution --source-root <固定 ART 解压根> [--dcp-dir data/dcpprofiles] [--out manifest.json]`。
  它递归读取 `.dcp` 字节、调用 `parseDcpMetadata`（失败即非零退出且不写半份清单）、
  输出内置 SHA-256、`profileName`/`uniqueCameraModel`/`profileCopyright`/
  `profileEmbedPolicy(+code)`。不保存 DCP 字节或像素数据，不读取/写入其他路径。
- 已生成 `docs/DCP-ATTRIBUTION.json`：固定 ART commit `1e0e12c6…`、tarball SHA-256
  `cee0ccf7…1855`、源目录 `data/dcpprofiles`；**160 个 profile** 全部解析成功，
  160 个路径与 SHA-256 互异且由独立 Python 重算逐文件一致（0 坏哈希）。字段覆盖：
  profileName 160、uniqueCameraModel 160、profileCopyright 126（其余 34 为 null）、
  profileEmbedPolicy 160（`NoRestrictions` 126、`AllowCopying` 34；code 3/0）。
  `ProfileEmbedPolicy` 只是嵌入偏好，不代表再分发许可；清单只记录归属元数据，不把
  DCP 文件纳入仓库或改标许可。
- 核实：MSVC 14.44 目标构建与全量 Lib **16/16、0 warnings**；WSL GCC 15 目标构建
  0 warnings，重生成 JSON 与提交文件 SHA-256 完全一致。`tests/unit/dcp-attribution.test.mjs`
  3 tests：定义/160 唯一性、字段/策略类型与分布；解压固定树可得时逐 DCP SHA-256
  全通过（临时树清理后在无树环境该条按设计 skip，设
  `CAPTRAW_ART_UPSTREAM_ROOT` 可启用）。JSON 为 UTF-8/LF、无 CR/控制字符/私用区字符。
- 边界：这是归属元数据清单，不是許可审计结论、完整发布物附件或 DCP 像素/兼容证明；
  最终分发时仍须按 GPL 与各 DCP 版权字段保留相应来源、许可与数据，真实发行包集成
  和 Adobe 数据禁令另按 `docs/DCP-COMPAT-AUDIT.md` 执行。

## Vulkan 能力探针（`captraw_vulkan_caps_probe`，GPU 试点前置）

- `tools/vulkan_caps_probe.cpp` 是 CaptRAW 自写、无 Vulkan SDK 头文件、无 loader 链接的
  运行时探针；CMake 目标 `captraw_vulkan_caps_probe`，可执行文件同时作为默认 Lib 构建目标
  （不注册 CTest，因此 CTest 仍 16 项）。它只做能力探测，**不是 compute 后端**。
- ABI：自写 64 位小结构，使用官方 Vulkan-Headers 1.4.341 临时头文件核对布局并
  `static_assert`：`VkApplicationInfo` 48、`VkInstanceCreateInfo` 64、
  `VkPhysicalDeviceProperties` 824、`VkQueueFamilyProperties` 24、
  `VkPhysicalDeviceMemoryProperties` 520 字节。运行时动态加载 `vulkan-1.dll` /
  `libvulkan.so.1` / `libvulkan.so` / `libMoltenVK.dylib` / `libvulkan.dylib`，按符号名
  解析 `vkCreateInstance`、`vkDestroyInstance`、`vkEnumeratePhysicalDevices`、
  `vkGetPhysicalDeviceProperties`、`vkGetPhysicalDeviceQueueFamilyProperties`、
  `vkGetPhysicalDeviceMemoryProperties` 及可选 `vkEnumerateInstanceVersion`。
- 输出：loader 名称/API 版本、实例目标 API 1.1、设备数量；每个设备名称/类型/API/driver/
  vendor/device、队列族 flags/count/compute 位、memory type/heap flags 与字节数；
  `--json` 同字段 JSON，`--require-hardware` 无不含 CPU/llvmpipe/lavapipe/swiftshader 的
  设备时退出 5；`--help` 退出 0、坏参数 2、无 loader 3、实例/枚举失败 4。
- 实测（2026-12-20）：Windows MSVC 14.44 构建 0 warnings，本机无 loader：
  help/坏参数/无 loader 返回 0/2/3；WSL GCC 15 构建 0 warnings，`libvulkan1` + Mesa
  lavapipe 输出 `llvmpipe (LLVM 21.1.8, 256 bits)`、type CPU、设备 API 1.4.335、
  loader API 1.4.341、1 个队列族 flags 0xf count 1（compute 可用）、1 个 4,103,970,816
  字节 deviceLocal heap、1 个统一 flags 0xf memory type；text 与 JSON 一致、stderr 空；
  `--require-hardware` 返回 5。临时解包的官方头/glslang 工具已清理，未做系统安装。
- 边界：未创建逻辑设备或计算 pipeline，无 SPIR-V/shader、GPU 像素对照或性能门槛
  测量；当前无非软件硬件 GPU，不得把 lavapipe 枚举当作 Vulkan 后端已启用或 1.5× 达标。
  详见 [docs/GPU-RESEARCH.md](../docs/GPU-RESEARCH.md) §5。

## Vulkan 曝光 compute 功能 pilot（条件构建，非产品后端）

- 新增 `tools/vulkan_exposure_pilot.cpp`、`tools/vulkan_exposure.comp` 与预编译
  `tools/vulkan_exposure_spv.hpp`。CMake 用 `find_path(vulkan/vulkan.h)` 条件构建目标
  `captraw_vulkan_exposure_pilot`；官方头存在时可加 `-DCMAKE_INCLUDE_PATH=<include-root>`。
  头文件不存在时明确打印 `Vulkan exposure pilot skipped` 并跳过该目标，不影响默认 Lib
  构建。源码定义 `VK_NO_PROTOTYPES`，运行时不链接 loader，全部通过
  `vkGetInstanceProcAddr`/`vkGetDeviceProcAddr` 动态解析。
- shader：`#version 450`，`local_size_x=64`，绑定 0 为 std430 storage buffer 的 float
  数组，push constant 一个 float `factor`；`gl_GlobalInvocationID.x` 越界检查后逐 float
  乘 factor。SPIR-V 为 glslangValidator 16.2.0（`-V --target-env vulkan1.1`）离线生成，
  305 words/1220 字节，SHA-256 `f38eaf59b6f425988727ec09a21c1e73b5fb2035aacb7f5b4651637883d315bd`。
- pilot 执行：创建 Vulkan 1.1 实例，枚举物理设备并只选 API>=1.1 且有 compute queue 的
  设备；默认拒绝 CPU/llvmpipe/lavapipe/swiftshader 软件设备（返回 5），
  `--allow-software` 才允许用于功能测试。创建逻辑设备/队列、`VK_BUFFER_USAGE_STORAGE_BUFFER_BIT`
  缓冲区（4096 floats）、选择 `HOST_VISIBLE|HOST_COHERENT` 内存类型、创建 descriptor set
  layout/pool/set、pipeline layout（push constant 4 字节）、shader module、compute pipeline、
  command pool/buffer、fence；记录 HOST→COMPUTE 与 COMPUTE→HOST memory barrier 后 dispatch
  `(4096+63)/64=64` 个工作组；等待 fence（5 s 超时），直接读取映射的 coherent 内存，与 CPU
  `input[i] * factor` 逐元素对照（容差 1e-6），失败时 `vkDeviceWaitIdle` 并清理对象。
- 实跑（2026-12-20 WSL GCC 15，临时解包官方头）：
  - 构建 `captraw_vulkan_exposure_pilot` 0 warnings；默认拒绝软件设备退出 5；
  - `--allow-software` 选用 `llvmpipe (LLVM 21.1.8, 256 bits)`，API 1.4.335，queue
    family 0，memory type 0，spvWords 305；4096 floats、factor 0.75，`mismatches=0`、
    `maxAbsError=0`、`result=PASS`；一次首跑 `submitWaitMs≈14.99`，第二次 JSON 约
    `0.93 ms`（仅记录，不是性能基线/门槛证据）；
  - `--json` 输出一致、stderr 空。
- 可配置基准/门槛（Round44）：`--elements N`（1..16,777,216，默认 4096）、
  `--iterations N`（测量样本 1..200，默认 1）、`--require-threshold`（要求至少 20
  样本，且 CPU/GPU 加速比 P50 与 P95 **均 ≥1.5×**，不达标退出 8；不满足样本数用法
  错误退出 2）。每轮 GPU 计时覆盖 `resetFences`→mapped 内存上传→`vkQueueSubmit`→
  `vkWaitForFences` 完成后读回可见；结果校验放在计时窗口外；CPU 计时为连续数组逐 float
  乘法循环，输出在计时后回读校验。`--json` 增加 `iterations`、`cpuP50/P95Milliseconds`、
  `gpuP50/P95Milliseconds`、`speedupP50/P95`、`requiredSpeedup`、`thresholdRequired`、
  `thresholdPassed`；`ok`/`result=PASS` 只表示功能与像素一致，不表示门槛通过。
  - Round44 实测（2026-12-20，同一 WSL GCC 15 lavapipe，临时官方头，0 warnings）：
    功能默认 4096 floats/1 样本仍 PASS、0 mismatch；非法样本/元素用法退出 2。
    1,048,576 元素 21 样本文本运行：CPU P50 `0.455698 ms` / P95 `0.759135 ms`，GPU P50
    `0.763886 ms` / P95 `1.03839 ms`，speedupP50 `0.596552` / speedupP95 `0.731069`，
    `thresholdRequired=true thresholdPassed=false`，退出 **8**。紧随的 JSON 运行：
    CPU P50 `0.406838 ms` / P95 `0.509756 ms`，GPU P50 `0.752721 ms` / P95 `0.7942 ms`，
    speedupP50 `0.54049` / speedupP95 `0.641848`，仍退出 **8**、0 mismatch。两次差异
    说明这是软件设备上的单次试跑数据，不是稳定硬件基准。
- 边界：**不是生产 GPU 后端**。只覆盖一个极简逐 float 乘法 shader 与 host-coherent
  小型缓冲区，无 staging/device-local 优化、tiling/预算/超时恢复/取消/多算子链；
  只测试 lavapipe 软件设备且默认路径拒绝它；没有硬件 Vulkan 设备、没有 GPU vs CPU
  加速达标结论（上述 lavapipe 数据远低于 1.5×，并正确退出 8），也未在 Windows MSVC
  编译该可选目标（本机无 Vulkan 头）。该合成 harness 不等同产品端到端帧提交/适屏
  交互，不能用于把 `auto` 切换为 GPU。
  详见 [docs/GPU-RESEARCH.md](../docs/GPU-RESEARCH.md) §5。

## 验证状态与已知限制

- **2026-12-20 最新（saturation DSO + 六模块链接入后；MSVC 静态/共享与 Clang 静态、WSL GCC OFF/ON 均 18/18、0 warnings，77,716 checks）**：Windows MSVC 14.44 与 Clang-cl 23.1.7
  静态 Release 各 **18/18 CTest、0 failures、0 warnings**；WSL2 Ubuntu GCC 15.2.0 的
  静态与 `BUILD_SHARED_LIBS=ON` 各 **18/18、0 failures、0 warnings**。各测试计数：kernel 292、
  loader 91、exposure 1929、tonecurve 2357、whitebalance 2721、dcp_metadata 2437、
  dcp_tables 10438、dcp_color 932、colortemp 54080、dcp_apply 1220、softlight 169、
  softlight 模块 125、chmixer 218、chmixer 模块 265、operator family 106、blackwhite 197、saturation 47、saturation 模块 92，默认合成合计 **77,716**；
  真实 160 DCP 扫描本轮未重跑（前轮带扫描 77,629；叠加新 smoke 的 78,199 仅为算术值）。MSVC 共享配置已复测 **18/18、0 warnings**。
  构建临时目录已清理。
- （较早快照，计数已被上条取代）2026-12-20 Windows x64：MSVC 14.44 BuildTools + CMake/Ninja 原生编译 `BUILD_SHARED_LIBS=OFF` 与 `ON` 两种配置均成功，`ctest --output-on-failure` 两套各 **10/10** 通过：`captraw_kernel_smoke` 292 checks、`captraw_module_loader_smoke` 91 checks、`captraw_exposure_module_smoke` 1929 checks、`captraw_tonecurve_module_smoke` 2357 checks、`captraw_whitebalance_module_smoke` 2721 checks、`captraw_dcp_metadata_smoke` 纯合成 2437 checks（含大小端合成 DNG IFD0 嵌入 DCP 标签）、`captraw_dcp_tables_smoke` 10,438 checks、`captraw_dcp_color_smoke` 932 checks、`captraw_colortemp_smoke` 54,080 checks、`captraw_dcp_apply_smoke` 1220 checks，十者均 0 failures（静态与共享结果相同；曝光/色调曲线/白平衡 smoke 分别通过 CTest 的 `$<TARGET_FILE:captraw_exposure_module>`/`$<TARGET_FILE:captraw_tonecurve_module>`/`$<TARGET_FILE:captraw_whitebalance_module>` 参数加载实际模块；DCP 元数据 smoke 另以 argv 对固定 ART 的 160 个 `.dcp` 扫一次，160/160 通过、带扫描 2598 checks 0 failures；DCP apply smoke 对固定 ART 的 160 个 `.dcp` 另扫一次：160 parsed / 160 prepared / 160 applied，带扫描 1700 checks 0 failures；这两项 160 DCP 扫描计数为前轮实测，本轮未重跑，带扫描总计 77,138 由前轮扫描总计 74,417 + 本轮 whitebalance 2721 计算；两套构建目录位于 `%TEMP%` 并在完成后清理）；默认合成合计 **76,497 checks**（多出 whitebalance 2721），带 160 DCP 扫描合计 **77,138 checks**。
  `tests/exposure_module_smoke.cpp` 覆盖错误 id/版本被拒、实际 `captraw_module_load`
  成功与 descriptor/manifest/算子字段校验、规范零 halo ROI 映射（裁剪/空/不相交/
  越界/非法参数）、EV 0/+1/-1/+2.5/-0.75/+3.3/+16/-16 下逐通道与 `std::ldexp`
  （整数 EV，逐位含零符号）及双精度 `exp2` 参考公式（非整数 EV）比对、HDR 值
  1000 在 +1 EV 下不被裁剪（输出精确为 2000）、`params_size == 0` 与零初始化/
  NULL options 的恒等默认、带不同行填充 stride 的 ROI 与越界 ROI 裁剪、小输入大输出
  只写映射区域、坏参数（NULL 非零 size、size 1/3/5/8、NaN/±Inf/越界/边界相邻值）
  被拒且输出不变、NaN/±Inf/`±FLT_MAX` 输入像素的传播与溢出、未对齐但有效的参数
  指针可用、空/溢出/未对齐/步幅非法/格式不匹配的 view 与无效/空/不相交 ROI、
  经执行器空 ROI 短路时跳过 EV/size 校验而执行器级 NULL 参数检查仍优先、直接
  `execute` 先校验参数再判空 ROI 的对照、直接 `execute` 回调的错误码、入口/首行/
  行间/执行后取消与精确轮询次数、取消回调抛异常、卸载幂等与重载；
  MSVC `/W4 /permissive-` 构建无警告（静态/共享两套均为 0 warning）。
- `tests/tonecurve_module_smoke.cpp`（**2357 checks**，详见上文 `captraw_tonecurve_module`
  节）：覆盖加载/身份/descriptor、参数二进制契约（magic/version/flags/reserved/count
  1..65536/精确 size、未对齐指针、全部坏参数与畸形曲线不写输出）、空参数与 ART
  all-x==y 恒等捷径的位级不变（不裁剪）、独立 Python 预计算的 N=5 样条 15 组固定向量
  （灰阶/七种通道序/负值与 >65535/NaN/±Inf）、两点线性曲线独立参考与手算值、近恒等
  样条仍裁剪的对照、ROI 裁剪/padding/不同 stride/大小输入输出、原位与部分重叠/相邻
  视图、坏 view/格式/ROI、直接 `execute` 与执行器空 ROI 短路校验顺序、取消精确轮询
  次数与入口/行间/执行后/空 ROI/恒等/抛异常取消、卸载幂等与重载；所有期望来自冻结
  数值、手算或测试内独立参考，不是 ART 运行时像素 oracle；MSVC `/W4 /permissive-`
  静态/共享两套均为 0 warnings。
- `tests/whitebalance_module_smoke.cpp`（**2721 checks**，详见上文
  `captraw_whitebalance_module` 节）：覆盖加载/身份/descriptor、36 字节小端参数契约
  （magic/version/flags/reserved/精确 size、全部截断前缀与尾随字节、NULL、未对齐、
  非有限 temperature/green/equal、大端字节按小端解码）、空参数位级恒等、9 组冻结乘子
  参数下的逐位 float32 像素向量（期望由 `colortemp_smoke.cpp` 独立 Python 快照离线
  算出，不调用被测 `getMultipliers`）、23 个冻结快照 × 20 种有限值网格、非有限输入
  像素的硬编码位期望、temp/green/equal clamp 委托与方向检查、ROI/padding/裁剪/大小
  输入输出、坏 view/格式/ROI、原位与部分重叠/相邻视图、直接 `execute` 与执行器空 ROI
  短路顺序、取消精确轮询（4 行为 7 次）与部分写出/空 ROI/恒等/抛异常/直接调用取消、
  卸载幂等与重载；所有期望来自冻结快照或独立计算，不是 ART 运行时 oracle；MSVC
  `/W4 /permissive-` 静态/共享两套均为 0 warnings；`dumpbin /exports` 实测两套
  `captraw_whitebalance_module.dll` 均只导出 `captraw_module_query_v1`。
  `tests/kernel_smoke.cpp` 的断言覆盖 ABI/错误码、Buffer 正常/畸形/分配失败/
  未对齐分配回滚/释放回调异常后视图清零与幂等重试、ROI/halo 裁剪与溢出及出参
  别名、manifest/ABI、亮度算子与执行器、格式/后端/坏算子错误、取消（执行前、
  执行中、执行后、空 ROI/空映射时的取消优先级）、异常边界、FNV 测试向量、
  `params_hash` 对合法 `uint64_t` 存储/输入对象重叠的别名写入及缓存键布局/
  确定性/容量不足不写入/出参别名；`tests/module_loader_smoke.cpp` 覆盖示例 DSO 加载与
  manifest/ABI/身份/算子描述符校验、ROI 映射与 `captraw_execute_serial` 执行、
  无效参数/裸文件名、不存在路径、非库文件、缺入口、错误 ABI、错误 id/版本、
  重复加载/卸载/重载及空安全卸载；新增越界枚举值通过 `memcpy` 字节构造。
  编译期间修了两处：测试局部变量重名、以及 CTest 无交互环境下 Windows 对非 DLL
  文件调用 `LoadLibraryExW` 的 hard-error 对话框挂起；加载器现在用 RAII 线程错误
  模式 guard 覆盖 `GetFullPathNameW`/`GetFileAttributesW`/`LoadLibraryExW` 整个
  区间并在所有返回路径（含异常）恢复。离线共享/未就绪可移动介质上的 hard-error
  行为仅静态推演，未在无响应设备上实跑。
- `tests/dcp_metadata_smoke.cpp` 的 DCP 覆盖：自生成 LE/BE 最小（仅必需 ColorMatrix1）
  与全字段 DCP、inline（SHORT/LONG）与 offset 值、全部 19 个已解析标签、未知/重复未知
  标签（含恶意 type/count/offset）、缺可选字段/编码、编码 0/1、identity 与两点曲线、
  大小端合成 DNG IFD0 嵌入 DCP 标签（DNGVersion/DNGBackwardVersion/CFAPlaneColor/
  BlackLevelRepeatDim/BlackLevel/AsShotNeutral 非 DCP DNG 标签跳过；未知标签大 count/
  未知 type/越界与 EOF 后 value offset 不读取；无 DCP 标签 DNG-like IFD0 返回
  `MissingRequiredTag`；截断 IFD0/缺 next-IFD 指针 `InvalidIfd`、已解析值截断
  `TagValueOutOfBounds`；DNG 内错误 type/零 count/偏移越界/重复 ProfileName/ToneCurve NaN/
  EmbedPolicy=4 严格拒绝）、
  `will_interpolate` 组合、策略 0..3、温度表全部取值；拒绝用例覆盖 null/空/短 header、
  坏字节序/magic、IFD0 offset 越界、count 0/1001/65535 与 1000 条目边界、目录缺少
  next-IFD 尾字节、完整 DCP 的每一个前缀截断、重复关键标签、全部标签的坏类型/零
  count、固定 count 与表数据 count 错误、矩阵/基线值偏移越界、ASCII 缺 NUL、零分母、
  NaN/Inf 表数据与曲线、曲线无序/相等/越界/过短/奇数 count、dims h=0/s<2/v=0/乘积
  超限、dims/data/encoding 依赖不一致；MSVC `/W4 /permissive-` 静态/共享两套构建
  均无警告。真实样本扫描仅调整了 magic 0x4352 兼容（见 DCP 章节）。
- `tests/dcp_tables_smoke.cpp` 的覆盖（全部为合成 `DcpMetadata`，无真实 DCP 像素样本）：
  DCP HSV 原色/黄色/中间色/灰色阈值/负值返回 false 且输出不动/零最大不除零/hue 回绕边界
  `h=6` 与 `5.9999`/非有限与超大 hue 的防御分支/60×5×5 网格 HSV→RGB→HSV 往返；
  `hueInterpolate` 线性、360 取模、负被除数、`d>180` 手算值 82.5、64.375、37.5；
  `DcpTableInfo` 6×2×1、6×2×3、90×30×1、1×2×1、h_scale/s_scale/v_scale/max/hue_step/
  val_step/srgb_gamma、非法维度/溢出/尺寸不符与状态文本；2.5D 常数/恒等/双线性、行回绕、
  饱和夹取与超末列外推（`s=1.5` 得 `s_out=4.5`）、表大小/篡改 info/非有限 HSV 拒绝；
  3D 恒等、三线性不同角点、`val_divisions==2` 走 3D、srgb false 与 true 的 gamma 往返
  （与测试内独立 `gamma2`/`igamma2`+LUT 参考比较）、2.5D+srgb 只做 inverse 的 ART 行为、
  `s/v` 在 hsd 内不裁剪、3D 行回绕；`makeHueSatMap` 无表/单表/首选 1/2/其它值/
  冷热端点/倒序温度/白平衡温度 0 K 与负温度/非有限温度回退/温度 0 或相等回退/缺失或 `0xFFFF`
  第二光源哨兵及 `0xFFFE` 非哨兵/中间温度 reciprocal mix 与独立参考逐项比对/尺寸不符与
  空 data2 回退；`AdobeToneCurve` 恒等与空/单点禁用、两点线性 .5 的纯红/七种大小分支/
  灰色/裁剪 100000→65535/−200→0/非灰中间通道手算、控制点不跨 [0,1] 的线性平坦延伸、
  三点自然三次样条在 t=0.25 手算 ≈5120（排除线性/二次/逐通道 LUT）、非灰三通道
  `(32768,16384,8192)` 手算 `g'≈6912`、近恒等 DiagonalCurve 捷径仍启用、畸形曲线
  （无序/递减/单点/NaN/±Inf/越界）拒绝并清空旧 LUT；非有限数值回归：`{(0,0),(1e-310,0.5),(1,1)}`
  及 `1e-320`/最小次正规/`1e-308`/`1e-200`/中段极小间距/四点极小间距等有限、[0,1] 且 x
  严格递增但产生非有限 `ypp` 或 float LUT 的样条曲线返回 `InvalidToneCurve`、清空旧 LUT、
  `apply` 不写，有限输出的 `1e-8` 小间距曲线仍 `Ok`；正常 linear/spline/小间距已建曲线
  对含 NaN/±Inf/负值/>65535/边界的输入组合 `apply` 输出无 NaN 且有限（`applyDcpTables`
  也验证该回归返回错误且像素不动、关闭 tone 后同一元数据走快路径）；`applyHueSatMap` 常数表纯红手算
  `(32767.5,24575.625,16383.75)`、负 RGB 不动、恒等往返、hue 5.9+30°回绕到 0.4、
  双光源温度/首选/无效温度/缺第二光源回退；LookTable 常数、`CLIP01`、负通道 max(.,0)、
  恒等往返、3D srgb 与 2.5D srgb 分支、空 data 禁用、baseline 单独 0/±1/0.5/关闭/
  快路径不裁剪/恒等 tone 仍走快路径、Look+baseline 的 FCLIP 与 65535.5→HSV→(65535,0,65535)、
  baseline 先于 tone 的手算次序、tone 关闭与完整四阶段顺序 sanity；`applyDcpTables` 的
  HueSatMap 选项/调用者 base table 覆盖/错误尺寸/缺表或空 data1 跳过/负像素不改/
  畸形 HueSatMap/LookTable/tone 返回错误且像素不动/关闭后忽略畸形表；MSVC `/W4 /permissive-`
  静态/共享两套构建均无警告（测试中 2 次 const 条件/optional<uint16_t> 隐式转换警告已在
  测试侧消除）。`makeHueSatTableInfo`、`applyHsdTable`、`AdobeToneCurve`、`applyHueSatMap`、
  `applyDcpTables` 的预期值来自手算或测试内独立公式，不等于 ART 实际运行 oracle。
- `tests/dcp_color_smoke.cpp`（932 checks）：覆盖颜色常量、矩阵乘法/混合/白点适应/求逆、
  `xyzToXy`/`xyToXyz`/`xyCoordToTemperature`、`computeCameraNeutral`、
  `findXyztoCamera`（首选/自动/回退）、`neutralToXy` 迭代与非收敛、
  `makeXyzCam`（双光源、forward-matrix、Bradford 回退与错误路径）及状态消息；期望
  来自手算或独立参考实现，不是 ART 运行时/像素 oracle。
- `tests/colortemp_smoke.cpp`（54,080 checks）：覆盖默认/占位/乘子/温度模式构造、
  23 个乘子快照、4000 K 分支阈值、green/equal 方向、clamp 与 `clipped()`、
  `useDefaults`、`update`、相等语义、非有限输入异常、极端有限值、有限网格不变量与
  `mul2temp` 往返（含 4000 K 附近非唯一）；快照来自独立 Python 实现，不依赖 ART 运行时。
- `tests/dcp_apply_smoke.cpp`（1220 checks；详见上文 `captraw_dcp_apply` 节“测试与验证
  状态”）：纯合成 metadata 覆盖 prepared profile 的 apply/step2 全部分支、开关自动
  disable、forward/preferred 选择、工作空间矩阵方向与 ProPhoto 标志、错误状态与出参
  不变、复用/拷贝/移动以及三种 tile 与单像素一致；另可选扫描固定 ART 160 个 `.dcp`
  做 prepare/apply 健壮性 sanity（160/160/160，带扫描 1700 checks）。期望来自手算、
  测试内独立双精度参考与 `dcp_color`/`dcp_tables` 已测试公共原语，不是 ART 像素 oracle。
- 人工静态审阅了头文件/实现签名、include 与括号配对、LF 行尾和无第三方依赖。Clang
  23.1.7 + clang-cl 的 Round 6（`dcp_apply`/P3/DNG 用例之前）快照在静态无 sanitizer、
  静态 ASan、共享 ASan 三套配置各 **7/7 CTest** 通过（68,709 checks / 0 failures，见
  [docs/KERNEL-ASAN-REPORT.md](../docs/KERNEL-ASAN-REPORT.md) 的 Round 6 节）；ASan
  下对 `parseDcpMetadata` 的定向/随机探针 108,596 次、`applyDcpTables` 20,000 次无异常。
  Round 7（P3/DNG 用例之前）三套配置各 **8/8 CTest** 通过（69,940 checks / 0 failures，
  含 DCP apply 1162 checks），见该报告 Round 7 节。之后 `dcp_apply` P3 修复清除了
  apply smoke 的未用函数警告，clang-cl 单编 `dcp_color.cpp`/smoke 也已无警告。
  2026-12-20 本轮 DNG IFD0 用例加入后，另用 clang-cl 23.1.7 单独编译并运行
  `dcp_metadata.cpp` + `tests/dcp_metadata_smoke.cpp` 的 ASan 版本（`/fsanitize=address`、
  `/MD`、`ASAN_OPTIONS=detect_leaks=0:halt_on_error=1`，可执行文件依赖
  `clang_rt.asan_dynamic-x86_64.dll` 并导入 42 个 `__asan_*` 符号）：纯合成 **2437 checks /
  0 failures**、无 ASan 报告（仅 `dcp_metadata`）。当前 11 个测试默认合成合计
  **76,666 checks**（whitebalance 2721、tonecurve 2357、metadata 2437、apply 1220、
  softlight 169），带固定 ART 160 个 DCP 扫描合计 **77,307 checks**（metadata 2598、apply 1700；扫描
  计数沿用前轮实测，本轮未重跑）；P3/DNG/色调曲线/白平衡模块
  之后未重跑全套 ASan（色调曲线与白平衡模块及 smoke 未做 clang/ASan 验证）。Linux 补充：
  WSL2 Ubuntu GCC 15.2.0 已默认静态与共享均 **11/11** 通过（76,666 checks/0、0 warnings）；
  Core ASan+UBSan 旧 13/14 的 BufferStore 巨分配测试例外已于 Round86 修复为 22/22
  （见 `docs/LINUX-VERIFICATION.md`）。Round87：当前全量 Lib 18/18 在 WSL GCC ASan+UBSan
  Round89 起完整 `-fsanitize=address,undefined`（无 `-fno-sanitize=enum`）下静态 OFF 与共享 ON
  均 **18/18、77,716 checks / 0 failures、0 warnings**，无 ASan/UBSan/leak 报告：仅对 5 个测试
  `enum_from_bits` 非法枚举夹具及三个故意接收非法枚举的 ABI 校验入口（`prepare_spec`、
  `captraw_pixel_format_bytes_per_pixel`、`captraw_buffer_validate`）加函数级
  `no_sanitize("enum")`（GCC/Clang guard），未关其他 UBSan 项。MSVC14.44 与 Clang-cl23.1.7 静态
  普通 Release 各 18/18、0 warnings。未做 Clang UBSan 或 macOS sanitizer。 Round92 最终固定 ART 树复核 35 个上游 SHA 全通过，四来源/品牌测试含真实树 27/27 pass。
  尚未验证：macOS、GitHub Actions Runner（`.github/workflows/lib-kernel.yml` 尚未实跑）、`/WX`、
  ABI 结构布局独立实测，以及 `BUILD_SHARED_LIBS=ON` 之外的特殊链接配置（本机 static/shared
  构建与 CTest 的 `$<TARGET_FILE>` 参数传递已实际通过）。
- 未实现：ART 渲染/曝光/色调曲线/白平衡适配（含曝光、色调曲线与白平衡模块同 ART 的像素 oracle 对照，
  待 macOS）、
  DNG 容器解析与内嵌原始数据提取（`captraw_dcp_metadata` 可直接解析 DNG IFD0 中的 DCP 标签，
  但不另行定位/提取，也不做 DNG 专用容器解析）、文件/路径缓存、ICCStore/ICC profile
  解析与工作空间自动选择（`captraw_dcp_apply` 的像素 apply/step2 只接受调用者显式提供的白平衡、
  `preMul`/`cam_wb_matrix`、工作空间矩阵与 ProPhoto 标志，不链接 ICCStore/ColorTemp；
  `captraw_dcp_color` 只提供相机颜色矩阵/neutral 与显式白平衡切片；`captraw_dcp_tables`
  只覆盖无矩阵的 HueSatMap/LookTable/Adobe tone curve/baseline 纯 CPU 切片；
  `captraw_colortemp` 只做温度/green/equal 乘子模型；`captraw_whitebalance_module` 已通过
  公共 C ABI 把它桥接为像素算子，但尚未与 ART 完整渲染做像素 oracle 对照）、
  Adobe Camera Raw 默认曲线注入、DCP 表/颜色矩阵/色温模型/prepared apply 与真实 ART
  渲染或真实 ICC profile 的像素 oracle 对照（各模块尚未在 ART 完整渲染中做差分；
  `captraw_dcp_metadata` 只解析 TIFF IFD0 中的 DCP 元数据，独立 DCP 或 DNG IFD0）、
  Vulkan/GPU、并行执行、图/计划调度、
  原子输出提交/暂存分配、
  BufferStore/热温冷缓存、持久键存储、RGBA 算子执行与任何性能数据。
  `captraw_buffer_alloc` 之后的算子内临时分配仅预留 allocator 参数，演示算子不使用它。
- 架构缺口（`docs/ARCHITECTURE.md` 的目标要求，本骨架未实现）：模块 manifest
  尚无依赖列表与制品内容哈希字段（当前未做依赖解析或制品哈希校验）；算子描述符
  尚无参数 schema、精度声明与取消点描述（演示算子的参数校验硬编码在实现中，精度
  仅由 `RGB32F_LINEAR` 枚举隐含，取消点只靠约定轮询）。这些字段的扩展会改变 ABI
  布局，应在 ABI 冻结前决定并提升主版本。

## 许可证

GPL-3.0-or-later，Copyright (C) 2026 CaptRAW Contributors（`captraw_dcp_metadata`
另保留 RawTherapee / `Copyright (c) 2012 Oliver Duis` 的上游版权与 GPL 声明；
`captraw_dcp_tables` 另保留 RawTherapee 的 `Copyright (c) 2004-2010 Gabor Horvath`、
`Copyright (c) 2011 Jan Rinze Peterzon`、`Copyright (c) 2012 Oliver Duis` 与
dcamprof 的 `Copyright (c) 2015 Anders Torger` 及 GPL 声明；`captraw_dcp_color`
另保留 `Copyright (c) 2004-2010 Gabor Horvath`、`Copyright (c) 2012 Oliver Duis`
及 GPL 声明；`captraw_colortemp` 另保留 `Copyright (c) 2004-2010 Gabor Horvath`
及 GPL 声明；`captraw_dcp_apply` 另保留 `Copyright (c) 2004-2010 Gabor Horvath`
与 `Copyright (c) 2012 Oliver Duis` 及 GPL 声明；`captraw_softlight` 另保留
`Copyright (c) 2018 Alberto Griggio` 与 `Copyright (c) 2004-2010 Gabor Horvath`
及 GPL 声明；六者均改编自固定 ART 源码，出处与改动见上文及
[docs/ART-IMPORTS.json](../docs/ART-IMPORTS.json)）。所有文件均带 SPDX 版权/License
头；除这六个 ART 派生模块外，内核/加载器/曝光/色调曲线/白平衡模块与测试为 CaptRAW 自写，未复制
ART 或第三方源码；其中色调曲线模块（`captraw_tonecurve_module`）链接并使用 ART 派生的
`captraw_dcp_tables` 数学，白平衡模块（`captraw_whitebalance_module`）链接并使用 ART
派生的 `captraw_colortemp` 数学，二者整体均以 GPL-3.0-or-later 分发（manifest 亦声明
该许可）。


## Windows 老显卡 D3D11 Compute 饱和度 pilot（Round100）

- `tools/d3d11_saturation_pilot.cpp`（仅 WIN32 构建，链接 `captraw_saturation d3d11 d3dcompiler dxgi`，无外部运行时）：D3D11 hardware FL11.0 + SM5.0 HLSL 按 `captraw::sat::apply` 公式执行 saturation +50/vibrance +20 并保留 alpha，`D3DCompile` 运行期编译 CS，StructuredBuffer/RWStructuredBuffer + staging readback。
- 真实 GTX 1070 结果（1,048,576 pixels，21 samples，`--require-threshold --json`）：**0 mismatches、maxAbsError 0.0234375（容差 0.25）、exit 0**；CPU P50/P95 **30.9175/43.8055 ms**，GPU P50/P95 **1.6389/1.7534 ms**，speedup P50 **18.8648×**、P95 **24.9832×**，均达 1.5× 门槛。4096 pixels/5 samples：0 mismatch、maxAbsError 0.015625、speedup P50 1.641×/P95 1.323×（小图未要求门槛）。
- 边界：这是 pilot/单算子常驻 buffer 测量，不是产品后端；未接多算子链、staging 上传耗时、取消/超时/device-lost、预算与模块 ABI，未跨硬件。仅 Windows D3D11 后备，不替代 Vulkan 跨平台后端或 macOS。浮点 GPU `pow` 与 CPU `std::pow` 差异在 0.25 容差内。


### Round 2（2026-12-21）：D3D11 backend ABI 增量

- `module.h` 新增 `CAPTRAW_BACKEND_D3D11=3`、`CAPTRAW_BACKEND_FLAG_D3D11=0x4`；既有 UNKNOWN/CPU/VULKAN 数值与 ABI major 不变。`internal.hpp` backend_is_known 与 `module.cpp` known_backends 接受 D3D11；通用 CPU 执行器仍拒绝 D3D11（UNSUPPORTED_BACKEND）。kernel smoke 292→295 checks（manifest flag接受、descriptor校验通过、serial执行拒绝），MSVC全量18/18 0 warnings，总77,719。D3D11 生产模块/通用后端尚未实现。


### Round 3：D3D11 硬件验收门槛 CTest

- CMake 选项 `CAPTRAW_ENABLE_HARDWARE_GPU_TESTS`（默认 OFF）；ON 且 `BUILD_TESTING` 时注册 `captraw_d3d11_saturation_hardware`，脚本 `tests/d3d11_saturation_threshold_check.cmake` 先运行 `--elements 4097 --iterations 1 --json` 验证非对齐像素正确性（0 mismatch/ok true），再运行 `--elements 1048576 --iterations 21 --require-threshold --json` 验证 rc0、0 mismatch、thresholdPassed true、backend d3d11/cs_5_0/required 1.5。默认 OFF避免无硬件CI假通过。
- 修正该目标的 CMake 顺序使 `${CAPTRAW_KERNEL_WARNINGS}` 已定义；MSVC `/W4 /permissive-` 重编0 warnings，开启选项实跑该 CTest **1/1 Passed（1.14s）**。


### Round 5：D3D11 阈值连续三次稳定性

- `d3d11_saturation_threshold_check.cmake` 改为连续3次 1M/21 `--require-threshold --json` 每次都必须 rc0/0 mismatch/oktrue/thresholdPassedtrue/cs_5_0/required1.5；4097非对齐smoke保留。
- 本机GTX1070 MSVC开启硬件选项实跑 CTest 1/1通过、编译0 warnings。三次 maxAbsError均0.0234375、mismatch0；speedup P50/P95：18.3943×/16.3044×、18.4380×/16.3590×、18.8847×/17.9935×；CPU P50约30.18–30.38ms，GPU P50约1.61–1.64ms。连续无门槛抖动。仍pilot非生产后端。


### Round 6：可复用 `captraw_d3d11` 静态 provider

- `include/captraw/d3d11.hpp` + `src/d3d11_saturation.cpp` + CMake static `captraw_d3d11`：`captraw::d3d11::saturationRgbaf32(input, output, pixels, Settings)`；Windows hardware D3D11/SM5.0，全平台编译（非Windows返回UnsupportedPlatform），参数校验null/zero/NaN/Inf/重叠指针InvalidArgument（重叠检查仅做基础区间，不做整数溢出完整证明）。每次调用创建资源，是正确性 API 非性能后端；未做ROI/cancel/fallback/module。
- `tests/d3d11_saturation_provider_smoke.cpp` 仅 WIN32+CAPTRAW_ENABLE_HARDWARE_GPU_TESTS 时构建/CTest：4097像素、alpha0.25..6.25、VS CPU `sat::apply` 容差0.25，GPU对照bad=0、输出alpha一致；参数错误分支通过。本机 MSVC /W4 0 warnings、CTest 1/1通过。


### Round 7：D3D11 provider 协作取消/超时边界

- `d3d11.hpp` 新增 `Status::Cancelled=5`, `Status::Timeout=6`, `CancelCheck`, `saturationRgbaf32Ex(...timeoutMilliseconds, cancel, user)`；timeout0禁用、取消/超时在设备创建前、Dispatch前和Map后复制输出前检查。返回Cancelled/Timeout不复制部分输出；不保证中断已提交GPU工作（D3D11 compute无强制preempt），属于任务边界契约。原saturationRgbaf32委托Ex无取消/无限时。
- `d3d11_saturation_provider_smoke` 硬件扩测：预取消calls1/输出仍777；回调sleep5ms配timeout1ms返回Timeout/输出仍777；正常路径4097像素bad0/alpha保留；MSVC /W4 0 warnings、CTest1/1通过。测试初版lambda取对象地址/误写Ex编译错误已修。仍未实现分块中取消、异步队列、资源会话复用/预算或DSO-模块。


### Round 8：D3D11 provider 非 Windows stub 编译与测试

- 新非WIN32 CTest `captraw_d3d11_saturation_stub_smoke`：无效参数InvalidArgument、合法请求UnsupportedPlatform且输出不变、Ex预取消Cancelled且输出不变。WSL GCC 15 构建0 warnings、全量CTest **19/19**通过（新增测试无CAPTRAW_CHECK计数，总checks仍77,719）；Windows硬件provider留给可选硬件测试。


### Round 9：D3D11 provider 对齐 CPU 边界语义

- 修复两处与 `sat::apply` 不一致：provider 现在分配前检查全部像素 RGB finite，任一 NaN/Inf 返回InvalidArgument且不写output；settings.saturation==0&&vibrance==0时验证finite后直接memcpy，保留负通道/alpha/位精确不变（之前shader仍floor）。saturation/vibrance非零仍GPU compute；alpha不检查finite（CPU同语义忽略alpha）。
- 硬件smoke新增Inf位置输出保持777拒绝、全零settings含负/极小值/alpha-300逐位identity校验；MSVC /W4 0 warnings、CTest硬件1/1通过、正常bad=0。非Windows stub合法非零仍Unsupported。


### 持久 D3D11 会话与显存预算（新 Goal Round28）

- `captraw::d3d11` 新增 opaque `Session`、`SessionOptions{maxBufferBytes}`、`createSession/destroySession/sessionCapacityPixels/saturationSession`；Status 新增 `BudgetExceeded=7`、`AllocationFailed=8`。默认每 buffer 上限 256 MiB，显式必须为 16 字节倍数且 [16B,1GiB]；非 Windows createSession 返回 UnsupportedPlatform。
- Session 复用 hardware device/context/shader/cb/input/output/staging/SRV/UAV；第一次请求按最小 65536 像素或 maxBuffer 容量起步按需翻倍，失败保留旧资源/容量；input Dynamic map WRITE_DISCARD，output/staging CopyResource/Map；会话调用串行非线程安全。取消/超时是任务边界（输入 finite 扫描不计时、Dispatch 不抢占），取消不复制输出；全零 settings 在确保预算之前 memcpy。
- `saturationRgbaf32Ex` 一次性调用也走创建/销毁默认会话；`saturationRgbaf32` 不变。原有 provider smoke 扩展会话复用两次比对、容量增长、maxBufferBytes=64px 上限/65px BudgetExceeded输出不变、同预算零设置identity、无效 options与null参数；GTX1070硬件CTest通过bad=0、MSVC /W4 0 warnings；WSL GCC全量19/19 0 warnings。仍非模块/统一后端/持久性能基准。


### 会话端到端吞吐 gate（新 Goal Round28 续）

- 新 `tools/d3d11_session_bench.cpp`（仅WIN32硬件选项构建 `captraw_d3d11_session_bench`）用持久Session每次调用包含输入Map上传、GPU compute、输出CopyResource/Map读回；参数 `--elements/--iterations/--require-threshold/--json`，输出含 implementation=session-e2e/capacityPixels。
- 复用可选硬件脚本注册 `captraw_d3d11_session_hardware`（4097 smoke + 连续3次1M/21阈值）；GTX1070实跑3/3通过、0 mismatch/maxAbs0.0234375、MSVC0warnings：CPU P50/P95分别29.5266/30.2979、29.6344/34.6313、29.6239/30.6883ms；GPU 7.8514/8.4213、8.3006/9.3057、8.3101/10.952ms；speedup P50 3.7607×/3.5702×/3.5648×，P95 3.5978×/3.7215×/2.8021×。相比常驻pilot 16–19×，每帧上传读回开销已量化；仍远高1.5×。此为单算子端到端正确性/吞吐gate，不是Shell产品链路或多算子链/预算压力验收。


### D3D11 饱和度 DSO（新 Goal Round28 续）

- WIN32新增共享库目标 `captraw_saturation_d3d11_module`（`modules/saturation_d3d11/saturation_d3d11_module.cpp`，链接captraw_kernel/captraw_d3d11）：模块id `captraw.modules.saturation.d3d11` v1.0.0、backend_mask D3D11、operator `captraw.saturation` backend D3D11/RGB32F_LINEAR。参数0字节恒等、8字节默认sRGB饱和/自然饱和、20字节仅接受与kSrgbDefaultLuminance位相等的行（自定义亮度行明确INVALID_ARGUMENT）；方法/ROI/stride/padding/重叠/取消契约对齐CPU模块，GPU执行用互斥保护的单例持久Session并将打包RGBA结果成功后才写回，错误/取消不写部分。
- 已知限制：按需会话为进程生命周期分配，不在DSO卸载静态析构里释放D3D设备（否则FreeLibrary loader lock内COM析构可挂起）；同进程反复load/unload每份模块会保留一个GPU会话直到进程退出，当前无ABI shutdown hook。仍为单算子DSO实验后端，未启默认/未接Shell多算子。
- 新可选硬件测试 `captraw_d3d11_saturation_module_hardware`：真实GTX1070 `1585 checks / 0 failures`，覆盖加载/descriptor/backend、跨stride/RGB ROI与padding sentinel、子ROI、取消不写、非有限拒绝、空参数位精确identity含NaN/Inf、20字节默认行接受/自定义行拒绝、in-place、格式/null错误；MSVC /W4 0 warnings。全量ON CTest **22/22**、0 warnings（4个D3D11硬件门+默认18测试），显式CHECK总数79,304；WSL非Windows仍19/19且不构建D3D11 DSO。


### 可选模块 shutdown 生命周期钩子与 D3D11 安全重载（新 Goal Round29）

- `module_loader.h` 定义可选符号 `captraw_module_shutdown_v1` / `captraw_module_shutdown_v1_fn`；loader 在 `captraw_module_unload` 删除handle数据后、native卸载前解析并调用它，吞掉异常保证仍会卸载。无该符号的旧模块行为不变。契约：无参、无异常跨ABI、调用方保证无执行/借用描述符在途。
- D3D11 DSO 导出 `captraw_module_shutdown_v1`：锁内销毁持久Session、delete heap `SharedGpu` 并清空槽；不再依赖静态析构释放COM。直接绕过loader原生卸载仍不会loader-lock死锁，但保留到进程退出。模块 smoke 加“加载/执行/卸载→重新加载/执行/卸载”通过，**1591 checks / 0 failures**。
- 验证：Windows MSVC默认OFF全量**18/18**、ON全量**22/22**（4硬件门+18常规）均0 warnings；WSL GCC15全量**19/19**、0 warnings。显式CHECK总数=79,304+6=**79,310**（默认测试不构建module smoke时仍79,304含其源码）。
- 一次ON回归时外部进程占用GPU（nvidia-smi显示97%）使pilot/session性能门exit8，0 mismatch；未放宽门槛或终止用户进程。GPU回到0%/10W后重跑ON全量**22/22通过**（pilot2.91s/session3.29s/module0.29s）。仍opt-in单算子DSO，不默认启用、未接Shell/多算子链/跨硬件总验收。


### 自定义亮度行支持与新 Goal Round30

- 修正Round28边界：D3D11 provider `saturationSessionRow` / 模块 20字节参数支持任意有限亮度行[3]，shader constant buffer扩为32B带rowR/G/B；默认`saturationSession`/8字节仍用`kSrgbDefaultLuminance`。模块不再拒绝自定义行，计算与CPU `sat::apply(..., customRow, ...)`同式，非有限行/参数仍INVALID_ARGUMENT不写输出。
- provider硬件smoke加`{0,1,0}`行 sat-100将通道变`max(G,2^-16)`并保alpha、NaN行不写输出；模块测试改自定义行逐像素对CPU容差0.25通过。D3D11模块smoke **1966 checks / 0fail**（原1591+375）。Windows MSVC ON全套**22/22、0warnings**，WSL GCC全量**19/19、0warnings**；显式CHECK总79,310+375=**79,685**（Round29 module check基准含重载）。


### D3D11 曝光算子 provider/DSO（新 Goal Round3）

- 同一持久Session增编译exposure shader与32B cbuffer；`d3d11.hpp` 增 `exposureSession/exposureRgbaf32Ex/exposureRgbaf32`：ev有限[-16,16]、gain=float(exp2(double ev))、RGB乘法不限制输入非有限值、alpha保留、复用预算/取消超时边界。原saturation API不变。
- 新WIN32 DSO `captraw_exposure_d3d11_module`（模块id `captraw.modules.exposure.d3d11`、operator `captraw.exposure`、backend D3D11）；4字节参数EV、0字节/EV0位精确identity含NaN/Inf、stride/ROI/padding/overlap/in-place/取消/非法参数同CPU模块，共享SingleSession+process-lifetime/shutdown hook。整数EV精确、分数EV float32容差8eps。
- 测试：provider硬件 smoke增EV2/-1.5/0、越界/NaN/Inf拒绝输出不变、预取消、一次性曝光；新 `captraw_d3d11_exposure_module_hardware` **2338 checks/0fail**。Windows MSVC ON全量 **23/23、0warnings**，WSL GCC非Windows全量 **19/19、0warnings**；显式CHECK总79,685+2338=**82,023**。尚未测曝光独立性能门槛或饱和+曝光常驻链，不默认启用。


### D3D11 常驻双算子链 saturation→exposure（新 Goal Round4）

- Session增加output SRV、mid UAV buffer与独立exposureCb；容量预算仍每buffer计算，链多一个device中间buffer。`saturationExposureSession`在一次输入上传后依次dispatch saturationRow→exposure（设备中间驻留）再一次读回；显式有限row、ev[-16,16]、输入RGB有限、alpha保留、取消/超时/错误不写输出。仍共享持久device/context/views。
- `d3d11_session_bench --chain` CPU执行sat::apply后再EV1 gain2，GPU调saturationExposureSession；可选CTest `captraw_d3d11_chain_hardware`复用4097 smoke+三次1M/21门槛。GTX1070：0 mismatch/maxAbs0.046875，run1 CPU42.55/49.61ms GPU10.45/16.15ms speedup4.072×/3.072×；run2 CPU31.35/109.14 GPU10.36/16.32 speedup3.026×/6.688×；run3 CPU30.86/36.98 GPU9.92/12.24 speedup3.111×/3.021×，三次均thresholdPassed=true。
- Windows MSVC ON全量 **24/24 0warnings**（6 D3D11硬件门+18常规），WSL GCC全量19/19 0warnings；新增断言为return码不改显式CHECK总82,023。仍opt-in链式API，未默认启用/自动算子图/更多算子/跨硬件。


### DeviceLost 与自动 CPU 回退入口（新 Goal Round7）

- Status新增`DeviceLost=9`；Session.lost在入口及Map失败通过D3D11 GetDeviceRemovedReason检测。新增 `saturationRgbaf32WithFallback` / `exposureRgbaf32WithFallback`：GPU成功返回Ok且usedGpu=true；UnsupportedPlatform/Unavailable/DeviceLost/DeviceError/BudgetExceeded/AllocationFailed可回退CPU暂存计算，成功才提交输出；InvalidArgument/Cancelled/Timeout不静默回退、不写部分输出。CPU回退保留saturation显式行/有限输入校验及exposure double gain乘法语义，定期poll取消/超时。
- Windows provider smoke验证auto saturation/exposure GPU成功usedGpu=true及预取消usedGpu=false不写；WSL stub强制createSession UnsupportedPlatform，验证CPU fallback usedGpu=false、sat结果与CPU apply位一致、exposure×2一致、取消不写、越界EV InvalidArgument。Win MSVC ON全量24/24 0warnings、WSL19/19 0warnings。未注入真实D3D设备移除故障；未自动启用或接入Shell默认backend。


### 链式自动CPU回退（新 Goal Round8）

- 新增 `saturationExposureWithFallback`：GPU双算子链成功usedGpu=true；恢复类错误回退CPU暂存：逐像素 sat::apply(settings,row) 后 double exp2(ev)乘法并一次提交；取消/超时周期检查不写部分输出，invalid不回退。
- stub验证CPU链回退usedGpu=false、结果与 sat 后×2 位一致、预取消不写；Windows GTX1070硬件验证auto链GPU成功usedGpu=true并与CPU ref*2容差0.1对齐。Win ON24/24 0warnings、WSL19/19 0warnings；captraw-libs远端run50742158303六jobs全success。仍无真实设备移除注入、链式回退在产品中的自动路由。


### Exposure 单算子性能负结果（新 Goal Round9）

- `d3d11_session_bench --exposure`（1M/21）真实GTX1070：0 mismatch/maxAbsError0（×2精确），CPU P50/P95 3.6453/7.2352ms，GPU 6.1902/6.5983ms，speedup P50 0.5889×/P95 1.0965×，thresholdPassed=false（exit8）；4097 smoke结果正确但GPU0.5238ms vs CPU0.0096ms。`--exposure`仅研究/正确性模式，未注册为门槛测试，不回退1.5×标准；说明线性乘法带宽/提交受限，不适合单独上GPU，双算子链收益来自算术重的saturation主导。


### 第三 D3D11 算子通道混合 provider（新 Goal Round20）

- 同一持久Session增chmixer shader与64B cbuffer（float4 rows[3]+count），`chmixerSession/chmixerRgbaf32` 接受row-major有限3x3矩阵：RGB混合逐分量`<0?0:result`（负值clamp、无上限、NaN传播、alpha保留、-0保留），复用上传/输出/staging/预算/取消/超时/DeviceLost；矩阵构建（RGB/primaries chroma模式）仍由CPU权威buildChannelMixerMatrix完成，GPU只执行已构建矩阵，暂不提供DSO/CPU fallback/独立性能门槛。
- 修正：HLSL cbuffer float数组按16B寄存器步长导致错值，改为float4 rows[3]与C++行pad填充后通过。真实GTX1070 provider smoke扩展矩阵混合/负clamp/alpha/NaN/非法矩阵拒绝/一次入口，pixels=4097 bad=0 rc0 0warnings。全量ON尝试时外部GPU占用97%导致既有性能门全失败（未放宽门槛/未声称通过）。


### D3D11 chmixer 按需模块与smoke（新 Goal Round21）

- 新WIN32 DSO `captraw_chmixer_d3d11_module`（module `captraw.modules.chmixer.d3d11` v1、operator `captraw.chmixer` backend D3D11），链接captraw_kernel/captraw_d3d11/captraw_chmixer。0/40/64字节参数解码与`buildChannelMixerMatrix`均复用CPU权威；GPU共享Session执行矩阵、ROI/stride/padding/overlap/in-place/取消/DeviceLost/shutdown同既有模块。无效mode/长度/越界系数/非有限矩阵拒绝且不写。primaries/chroma解码与构建委托CPU但本轮smoke仅验证0/40字节路径。
- `captraw_d3d11_chmixer_module_hardware`：真实GTX1070加载descriptor/backend、40字节矩阵混合负clamp/padding、0字节默认identity clamp、非法参数不写、null request、卸载重载，**37 checks/0fail**；MSVC build 0warnings，WSL全量19/19 0warnings，总CAPTRAW_CHECK82,060。未注册性能门/未默认启用；外部GPU占用约98%期间未重跑全量ON性能门。


### chmixer DSO 64字节 primaries 与取消补测（新 Goal Round22）

- 扩充`captraw_d3d11_chmixer_module_smoke`：构造64字节primaries payload（mode1、identity rgbToXyz、tweaks0），CPU `buildChannelMixerMatrix`/`applyChannelMixerRgb`作参考、GPU输出相对/绝对容差1e-4；非法hueTweak101拒绝不写；恢复合法40字节参数后预取消返回CANCELLED且sentinel不变。smoke **53 checks/0fail**（原37+16），MSVC build0warnings，总CAPTRAW_CHECK82,076。
- 调试记录：新smoke最初漏链captraw_chmixer导致LNK2019（修CMake测试链接）；取消用例因前一越界系数5001污染同一payload先报InvalidArgument（恢复500后通过）。均非产品逻辑缺陷；外部GPU负载下仍未重跑全量性能门。


### chmixer CPU 回退入口（新 Goal Round23）

- 新增`chmixerRgbaf32WithFallback(matrix,input,output,pixels,timeout,cancel,user,usedGpu?)`：GPU成功usedGpu=true；UnsupportedPlatform/Unavailable/DeviceLost/DeviceError/BudgetExceeded/AllocationFailed回退CPU暂存`applyChannelMixerRgb`逐像素（NaN/负clamp与CPU权威一致），最终取消/超时检查通过才memcpy；InvalidArgument/Cancelled/Timeout不回退不写。captraw_d3d11链接captraw_chmixer。
- WSL stub验证真实Unsupported→CPU fallback usedGpu=false、identity矩阵负值clamp/alpha、预取消用于不写、NaN matrix invalid；WSL19/19 0warnings；Windows provider smoke构建并运行4097 bad=0 rc0 0warnings。未把fallback接入DSO或产品自动路由；GPU仍高占用未跑全量性能门，总CHECK仍82,076（新增断言用return码）。


### chmixer fallback GPU 成功路径验证（新 Goal Round24）

- Windows provider smoke新增`chmixerRgbaf32WithFallback`真实GPU路径：`usedGpu=true`、矩阵/负clamp/NaN/alpha结果与直接`chmixerRgbaf32`一致；非有限矩阵返回InvalidArgument、usedGpu=false且不写。与Round23 WSL CPU回退路径共同覆盖两端。GTX1070运行pixels=4097 bad=0 rc0，build0warnings；总CHECK仍82,076（新增断言return码）。同时修正README一处`cmyapply`拼写。


### chmixer DSO 自动回退集成（新 Goal Round25）

- `captraw_chmixer_d3d11_module`在共享Session `chmixerSession`返回可恢复错误（UnsupportedPlatform/Unavailable/DeviceLost/DeviceError/BudgetExceeded/AllocationFailed）时调用已验证的`chmixerRgbaf32WithFallback`；DeviceLost/DeviceError先销毁共享Session槽，fallback自带CPU暂存并在最终取消/超时检查后提交；Cancelled/InvalidArgument等直接映射不回退。此前smoke仅覆盖正常GPU路径（53checks/0fail、0warnings）；设备丢失/错误自动回退分支尚未注入真实故障，仅结构性集成，不宣称已硬件故障验证。


### 常驻链 saturation→chmixer（新 Goal Round26）

- 新增`saturationChmixerSession(session,input,output,pixels,settings,row,matrix,timeout,cancel,user)`：复用既有Session/output SRV/mid UAV/chmixerCb，一次输入上传→saturation写output→chmixer读output写mid→一次读回；有限row/有限矩阵/RGB有限输入、alpha保留、取消/超时/DeviceLost/预算与不写部分输出同既有链。仍显式opt-in，未加DSO组合/CPU fallback/性能门。
- Windows GTX1070 provider smoke扩4097像素对照CPU `applyChannelMixerRgb(ref saturation)`容差0.1、alpha精确、NaN矩阵拒绝不写：bad=0 rc0 build0warnings；WSL全量19/19 0warnings；总CHECK82,076（新增断言return码）。外部GPU约98%高占用未跑性能门。


### saturation→chmixer 链式CPU回退（新 Goal Round27）

- 新增`saturationChmixerWithFallback`：GPU链成功usedGpu=true；恢复类错误回退CPU暂存逐像素sat::apply(settings,row)+applyChannelMixerRgb，取消/超时周期检查、最终一次memcpy；InvalidArgument/Cancelled/Timeout不回退。WSL stub验证Unsupported→CPU fallback与CPU权威结果位一致、usedGpu=false、NaN矩阵拒绝不写；Windows GTX1070 provider smoke验证GPU成功usedGpu=true与CPU参考tol0.1/alpha、NaN矩阵不写。Windows 4097 bad=0 rc0 0warnings，WSL19/19 0warnings；总CHECK82,076。未接入DSO/性能门/产品自动路由。


### chmixer 单算子性能研究负结果（新 Goal Round31）

- `d3d11_session_bench --chmixer`（矩阵固定0.5/0.25二进分数，CPU权威applyChannelMixerRgb、GPU chmixerSession持久Session端到端）：GTX1070当前外部GPU47%占用下1M/21，0 mismatch/maxAbs0，CPU P50/P95 3.1509/3.9358ms，GPU 8.3065/12.8758ms，speedup P50 0.3793×/P95 0.3057×，thresholdPassed=false（非require rc0）。只作研究模式，与exposure类似矩阵轻量算子受上传读回/带宽/提交开销主导，不适合独立默认上GPU；环境有外部负载，不定性为空闲精确性能门。未注册通过CMake门槛/未放宽标准。


### saturation→chmixer 链式benchmark模式（新 Goal Round32）

- `d3d11_session_bench --chain-chmixer`：CPU sat::apply后applyChannelMixerRgb固定矩阵，GPU saturationChmixerSession端到端（1M/21）。当前外部GPU98%占用下运行0 mismatch/maxAbs0.01171875、ok=true、implementation session-chain-chmixer-e2e；被严重抢占时CPU P50/P95 34.1383/94.4037ms vs GPU128.5443/144.4887ms，speedup0.2656×/0.6534× thresholdPassed=false。仅模式正确性/竞争环境观察，不作为该链空闲本征性能或门槛结论，未注册CMake性能门；build0warnings。


### D3D11 Session 精确内存统计（新 Goal Round33）

- 新增`sessionDeviceBufferBytes`/`sessionStagingBufferBytes`：未分配/null返回0；有容量时device=(capacityPixels×16×3 input/output/mid)+128常量缓冲(sat32+exp32+chmixer64)，staging=capacityPixels×16 host；供上层资源分级/显存预算查询，避免只靠maxBufferBytes猜实际占用。
- provider smoke断言：空会话0；cap65536 device3,145,856 bytes/host1,048,576；budget64 device3,200/host1,024；null0。真实GTX1070 provider4097 bad=0 rc0 build0warnings；WSL全量19/19 0warnings；总CHECK82,076。未接产品自动资源调度。


### Session 总设备/host内存预算（新 Goal Round34）

- `SessionOptions`新增opt-in `maxTotalDeviceBytes/maxTotalHostBytes`（默认0不改变既有每buffer cap行为）；ensureCapacity在分配/扩容前按真实公式检查总占用（device=cap×16×3+128、host=cap×16），超限BudgetExceeded保持旧容量/输出；每buffer预算仍先验证。
- provider smoke：maxBuffer2MiB、总量精确允许cap65536时1像素成功；70000像素输入/输出独立合法缓冲请求扩容，总量超限BudgetExceeded、容量保持65536、输出sentinel不变；初始device总量1000/host总量1000分别拒绝且容量0。GTX1070 4097 bad=0 rc0 0warnings，WSL19/19 0warnings；总CHECK82,076。未接上层自动资源调度。


### saturation→chmixer 正式硬件性能门（新 Goal Round36）

- threshold脚本支持PILOT_CHAIN_CHMIXER=ON→`--chain-chmixer`，CMake注册可选CTest `captraw_d3d11_chain_chmixer_hardware`（4097 smoke+三次1M/21≥1.5×）。GPU占用约36%时先独立三轮均通过：speedup P50 3.351×/3.386×/3.355×、P9593.204×/3.355×/3.269×；正式全量ON **26/26 CTest 0warnings**中该门跑到0mismatch/maxAbs0.01171875，GPU P50 11.22–13.11ms，speedup P50 2.491×/2.794×/2.979×、P952.372×/2.527×/3.630×，三次thresholdPassed=true。之前98%高争用结果仅记录共享抢占，不是本征结论。已注册为可选正式硬件门。


### chmixer DSO布局与逐行取消覆盖（新 Goal Round41）

- smoke扩到137checks：4×2 RGB缓冲width4、row stride15带padding，ROI{1,0,2,2}外padding/未选像素保持sentinel，ROI内按CPU buildChannelMixerMatrix(500/250/250)权威参考精确匹配；同视图in-place矩阵/clamp正确；输入与output.data()+3非相同重叠拒绝且原数据不变；取消回调第2行返回1时Cancelled且全部输出sentinel。修复测试仅：取消callback隐藏C typedef需命名函数；参考矩阵误用先前primaries值改按相同RGB参数构建。MSVC build0warnings，GTX1070 137checks/0fail；总显式CHECK82,160。未新增性能/fallback变化。


### chmixer/链 CPU回退超时边界（新 Goal Round43）

- WSL stub新增慢取消回调（sleep5ms、timeout1ms且回调返回0）验证`chmixerRgbaf32WithFallback`与`saturationChmixerWithFallback`在CPU回退进入像素计算前返回Timeout、usedGpu=false、输出777 sentinel不提交部分结果。WSL全量19/19 0warnings；总CHECK82,160（return码断言）。未接DSO自动路由/产品默认。


### 三算子常驻链 saturation→chmixer→exposure（新 Goal Round44）

- Session增mid SRV（mid原buffer已bind SHADER_RESOURCE，不增buffer/内存统计不变）；新增`saturationChmixerExposureSession`：一次上传→saturation写output→chmixer读outputSrv写mid→exposure读midSrv回写output→一次读回。有限row/matrix/ev[-16,16]、alpha保留、取消/超时/DeviceLost/预算与最终提交同既有合同。
- GTX1070 provider smoke新增4097像素三链：CPU参考sat::apply→applyChannelMixerRgb→×2，RGB容差0.1、alpha精确、非法EV不写：bad=0 rc0 build0warnings；WSL全量19/19 0warnings；总CHECK82,160。未增benchmark/性能门/CPU fallback/DSO封装，仍opt-in。


### 三算子链 CPU回退（新 Goal Round45）

- 新增`saturationChmixerExposureWithFallback`：GPU三链成功usedGpu=true；恢复类错误回退CPU暂存逐像素sat::apply→applyChannelMixerRgb→double×exp2(ev)转float，最终取消/超时通过才一次memcpy；InvalidArgument/Cancelled/Timeout不回退。
- WSL stub验证Unsupported→CPU回退usedGpu=false、结果与CPU权威位一致、alpha保留、非法EV不回退不写；Windows GTX1070 provider smoke验证GPU成功usedGpu=true对照CPU参考tol0.1/alpha，非法EV usedGpu=false不写。Win4097 bad=0 rc0 0warnings，WSL19/19 0warnings；总CHECK82,160。未增bench/性能门/DSO组合/产品自动路由。


### 三算子链 benchmark 与正式门槛（新 Goal Round46）

- bench新增`--triple-chain`（CPU sat→matrix→×2，GPU saturationChmixerExposureSession ev1，implementation session-triple-chain-e2e）；独立三连`--require-threshold`通过：0mismatch/maxAbs0.0234375，speedup P50 3.4059×/3.3049×/2.8568×、P95 2.2208×/3.0034×/3.2508×。
- threshold脚本支持PILOT_TRIPLE_CHAIN→--triple-chain，CMake注册正式CTest `captraw_d3d11_triple_chain_hardware`；GPU37%时全量ON **27/27 0warnings**，该门三轮GPU P50 10.8601/9.5094/9.3639ms、speedup P50 3.3237×/3.7094×/3.7721×、P95 2.7024×/3.5628×/3.4798×，均0mismatch/maxAbs0.0234375 thresholdPassed=true。


### exposure DSO重叠与逐行取消覆盖（新 Goal Round60）

- exposure module smoke扩2338→2342checks：非相同data指针重叠输入/输出拒绝INVALID_ARGUMENT且整个buffer保持原值；取消回调第2次调用返回1时第二行取消，Cancelled且整幅输出sentinel。修正一次测试夹具让input确实指向overlap同一buffer（首版错用原input导致成功）。GTX1070 smoke0warnings/0fail，总显式CHECK82,164。


### saturation D3D11模块重叠与逐行取消覆盖（新 Goal Round61）

- saturation module smoke 1966→1970checks：同buffer偏移输入/输出重叠拒绝InvalidArgument且整个buffer逐字节不变；第二行取消返回Cancelled且整幅输出sentinel/回调>=2次。GTX1070 MSVC0warnings、smoke0fail。至此saturation/exposure/chmixer三个D3D11 DSO均覆盖重叠拒绝与逐行取消耗；总显式CHECK82,168。
