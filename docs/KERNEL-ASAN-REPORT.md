# 内核 clang-cl 与 AddressSanitizer 独立验证报告

- 日期：2026-12-20
- 范围：在 Windows x64 上用 LLVM `clang-cl` 独立配置、构建并运行 `lib/` 的 CTest，覆盖静态/共享内核以及 AddressSanitizer（ASan）开启/关闭四种配置。这是工具链验证，不是功能开发。
- 基线：CaptRAW 仓库 `HEAD` `8f1f230`（含当时未提交的 `lib/` 骨架）。未修改 `lib/` 下任何源码、测试或构建脚本；仓库内仅新增本报告，未 commit/push。
- 构建位置：`%TEMP%\captraw-clang-wp3-20261220`（即 `C:\Users\He0xD\AppData\Local\Temp\captraw-clang-wp3-20261220`），下分 `build-static`、`build-shared`、`build-asan-static`、`build-asan-shared` 与 `logs`；验证结束后已按该明确路径清理。

## 工具版本

```text
clang version 23.1.7 (https://github.com/llvm/llvm-project 6532c21545b74e8dbc62183785d397da73e2442e)
Target: x86_64-pc-windows-msvc
Thread model: posix
InstalledDir: C:\Program Files\LLVM\bin
Build config: +alloc:rpmalloc
cmake version 4.5.2
LLD 23.1.7 (https://github.com/llvm/llvm-project 6532c21545b74e8dbc62183785d397da73e2442e)
Ninja 1.13.2
```

MSVC BuildTools 14.44 环境通过 `vcvars64.bat` 载入（提供 MSVC 头文件、库及 Windows SDK 工具；CMake 链接行显示 `--msvc-ver=1944`）。

## 结论

- `clang-cl` 默认静态内核、共享内核均构建成功，CTest 各 **3/3 通过**。
- ASan 在本机 Windows x64 上启用成功：静态内核与共享内核的 ASan 配置均构建成功，CTest 各 **3/3 通过**（使用 LLVM 自带的动态 ASan 运行时 DLL）。
- 四套配置共 12 次测试进程运行全部退出码 0，无测试失败，无 ASan 报告，未发现内核或测试的真实 bug，因此无需另开修复。
- Windows 上的 ASan **不支持 LeakSanitizer**：把 `ASAN_OPTIONS` 设为 `detect_leaks=1` 会报错退出；本次正确配置为 `detect_leaks=0:halt_on_error=1`（该平台默认不启用 leak 检测）。这属于运行平台限制，不是项目缺陷。

## 测试矩阵与结果

每条结果格式为“通过数/总数；各测试 checks/failures；测试进程退出码”。三个测试为 `captraw_kernel_smoke`、`captraw_module_loader_smoke`、`captraw_exposure_module_smoke`。

| 配置 | `BUILD_SHARED_LIBS` | Sanitizer | `CMAKE_BUILD_TYPE` | CTest | `captraw_kernel_smoke` | `captraw_module_loader_smoke` | `captraw_exposure_module_smoke` | 各测试退出码 | CTest 退出码 |
|---|---|---|---|---|---|---|---|---|---|
| clang-cl 静态、无 sanitizer | `OFF` | 无 | `Release` | 3/3 | Passed；295 checks / 0 failures | Passed；91 checks / 0 failures | Passed；1904 checks / 0 failures | 0 / 0 / 0 | 0 |
| clang-cl 静态、ASan | `OFF` | `address` + `use-after-scope` | `RelWithDebInfo` | 3/3 | Passed；295 checks / 0 failures | Passed；91 checks / 0 failures | Passed；1904 checks / 0 failures | 0 / 0 / 0 | 0 |
| clang-cl 共享、无 sanitizer | `ON` | 无 | `Release` | 3/3 | Passed；295 checks / 0 failures | Passed；91 checks / 0 failures | Passed；1904 checks / 0 failures | 0 / 0 / 0 | 0 |
| clang-cl 共享、ASan | `ON` | `address` + `use-after-scope` | `RelWithDebInfo` | 3/3 | Passed；295 checks / 0 failures | Passed；91 checks / 0 failures | Passed；1904 checks / 0 failures | 0 / 0 / 0 | 0 |

补充说明：

- “各测试退出码”除 CTest 判定通过外，另在四套构建目录中直接运行三个测试可执行文件（带与 CTest 相同的参数和 ASan 环境）复核，全部为 0。
- 四套构建日志中均没有 clang-cl 编译或链接警告，也没有 `C4127`（MSVC 已有的该警告未在 clang-cl 下出现）。静态两套在 configure 阶段仅出现 CMake `unused-cli` 警告：项目只启用 `CXX`，却传入了 `CMAKE_C_COMPILER`；不是源码警告，后续共享配置省略了该变量。
- 每个测试输出与 `ctest --output-on-failure -V` 的退出码均一致；ASan 两套配置共 6 次 CTest 测试执行与 6 次直接运行，输出中没有任何 `AddressSanitizer` 报错。

## ASan 启用证据

1. 实际编译行对内核、模块和全部测试目标都带有 `/fsanitize=address -fsanitize-address-use-after-scope`（公共默认 flags 为 `/DWIN32 /D_WINDOWS /EHsc`，后接 sanitizer flags），不是仅传了无效参数。
2. 实际链接行（CMake 直接调用 `C:\Program Files\LLVM\bin\lld-link.exe`）包含 `clang_rt.asan_dynamic-x86_64.lib`、`-include:__asan_seh_interceptor` 与 `/wholearchive:...\clang_rt.asan_dynamic_runtime_thunk-x86_64.lib`。
3. `dumpbin /dependents` 确认 ASan 配置的产物依赖 `clang_rt.asan_dynamic-x86_64.dll`：
   - 静态 ASan：三个 smoke `.exe` 以及 `captraw_exposure_module.dll`、`captraw_module_demo.dll`；
   - 共享 ASan：三个 smoke `.exe` 以及 `captraw_kernel.dll`、`captraw_exposure_module.dll`、`captraw_module_demo.dll`。
4. `dumpbin /imports` 查看静态 ASan 的 `captraw_kernel_smoke.exe`，可见 ASan 插桩实际调用的导入符号，例如 `__asan_init`、`__asan_register_globals`、`__asan_report_load1/load4/load8/load_n`、`__asan_report_store1/4/8/_n`、`__asan_stack_malloc_*`、`__asan_memcpy`、`__asan_memmove`、`__asan_memset`。
5. 运行时 DLL 位于 `C:\Program Files\LLVM\lib\clang\23\lib\windows\clang_rt.asan_dynamic-x86_64.dll`。运行测试前已将该目录放到 `PATH` 最前（本次未出现找不到运行时 DLL 的加载失败）。
6. 正向对照：在临时目录用相同 `clang-cl` ASan flags 编译了一个故意 use-after-free 的最小探针。运行时 ASan 输出 `ERROR: AddressSanitizer: heap-use-after-free`（`READ of size 4`）并 `ABORTING`，探针退出码 1。这证明该动态 ASan 运行时确实能拦截错误，而不是空跑。

## 实际执行的命令

以下均在仓库根目录、通过临时 `.cmd` 批处理执行（`call vcvars64.bat` 后设置 PATH）。`ROOT` 为上文临时目录。

### 环境前缀

```bat
set "ROOT=%TEMP%\captraw-clang-wp3-20261220"
call "C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\VC\Auxiliary\Build\vcvars64.bat"
set "PATH=C:\Program Files\LLVM\bin;C:\Program Files\CMake\bin;%PATH%"
```

### 1. clang-cl 静态、无 sanitizer

```bat
cmake -S lib -B "%ROOT%\build-static" -G Ninja -DCMAKE_BUILD_TYPE=Release ^
  -DCMAKE_C_COMPILER=clang-cl -DCMAKE_CXX_COMPILER=clang-cl -DBUILD_SHARED_LIBS=OFF
cmake --build "%ROOT%\build-static" --verbose
ctest --test-dir "%ROOT%\build-static" --output-on-failure -V
```

实测 configure / build / ctest 退出码 0。`CMAKE_C_COMPILER` 产生的 `unused-cli` CMake 警告见上。

### 2. clang-cl 共享、无 sanitizer

与第 1 节相同，但输出目录改为 `build-shared`、使用 `-DBUILD_SHARED_LIBS=ON` 并省略未使用的 `-DCMAKE_C_COMPILER=clang-cl`：

```bat
cmake -S lib -B "%ROOT%\build-shared" -G Ninja -DCMAKE_BUILD_TYPE=Release ^
  -DCMAKE_CXX_COMPILER=clang-cl -DBUILD_SHARED_LIBS=ON
cmake --build "%ROOT%\build-shared"
ctest --test-dir "%ROOT%\build-shared" --output-on-failure -V
```

实测 configure / build / ctest 退出码 0。

### 3. clang-cl 静态、ASan

```bat
set "ASAN_DIR=C:\Program Files\LLVM\lib\clang\23\lib\windows"
set "PATH=%ASAN_DIR%;C:\Program Files\LLVM\bin;C:\Program Files\CMake\bin;%PATH%"
set "ASAN_OPTIONS=detect_leaks=0:halt_on_error=1"
set "ASAN_LINK=/libpath:C:\PROGRA~1\LLVM\lib\clang\23\lib\windows C:\PROGRA~1\LLVM\lib\clang\23\lib\windows\clang_rt.asan_dynamic-x86_64.lib -include:__asan_seh_interceptor /wholearchive:C:\PROGRA~1\LLVM\lib\clang\23\lib\windows\clang_rt.asan_dynamic_runtime_thunk-x86_64.lib"
cmake -S lib -B "%ROOT%\build-asan-static" -G Ninja -DCMAKE_BUILD_TYPE=RelWithDebInfo ^
  -DCMAKE_C_COMPILER=clang-cl -DCMAKE_CXX_COMPILER=clang-cl ^
  -DCMAKE_MSVC_RUNTIME_LIBRARY=MultiThreadedDLL -DBUILD_SHARED_LIBS=OFF ^
  "-DCMAKE_CXX_FLAGS=/DWIN32 /D_WINDOWS /EHsc /fsanitize=address -fsanitize-address-use-after-scope" ^
  "-DCMAKE_EXE_LINKER_FLAGS=%ASAN_LINK%" "-DCMAKE_SHARED_LINKER_FLAGS=%ASAN_LINK%"
cmake --build "%ROOT%\build-asan-static" --verbose
ctest --test-dir "%ROOT%\build-asan-static" --output-on-failure -V
```

修复环境设置后，实测 configure / build / ctest 退出码 0。`C:\PROGRA~1` 是本机 `C:\Program Files` 的 8.3 短路径，仅用于避免 cmd 中给 lld-link 的完整路径参数嵌套引号；若机器没有 8.3 短名，应改为完整路径并给含空格的 `/wholearchive:` 参数正确加引号。`ASAN_LINK` 的内容来自 `clang-cl -###` 给出的驱动链接行。

### 4. clang-cl 共享、ASan

与第 3 节相同的 ASan 环境、编译与链接 flags，仅把输出目录改为 `build-asan-shared`、使用 `-DBUILD_SHARED_LIBS=ON`，并省略未使用的 `CMAKE_C_COMPILER`：

```bat
cmake -S lib -B "%ROOT%\build-asan-shared" -G Ninja -DCMAKE_BUILD_TYPE=RelWithDebInfo ^
  -DCMAKE_CXX_COMPILER=clang-cl -DCMAKE_MSVC_RUNTIME_LIBRARY=MultiThreadedDLL ^
  -DBUILD_SHARED_LIBS=ON ^
  "-DCMAKE_CXX_FLAGS=/DWIN32 /D_WINDOWS /EHsc /fsanitize=address -fsanitize-address-use-after-scope" ^
  "-DCMAKE_EXE_LINKER_FLAGS=%ASAN_LINK%" "-DCMAKE_SHARED_LINKER_FLAGS=%ASAN_LINK%"
cmake --build "%ROOT%\build-asan-shared" --verbose
ctest --test-dir "%ROOT%\build-asan-shared" --output-on-failure -V
```

实测 configure / build / ctest 退出码 0。

## 遇到的工具链/环境阻塞与处理（均非源码失败）

1. **默认 Debug 运行库 `/MDd` 被 clang-cl ASan 拒绝。**
   - 现象：首次 ASan configure 在 CMake 编译器检查阶段失败（退出码 1），报错 `clang-cl: error: invalid argument '-MDd' not allowed with '-fsanitize=address'`，并提示 `AddressSanitizer doesn't support linking with debug runtime libraries yet`。
   - 原因：CMake 的 try_compile 使用 Debug 运行库；clang-cl 的 ASan 链接不支持调试 CRT。
   - 处理：加 `-DCMAKE_MSVC_RUNTIME_LIBRARY=MultiThreadedDLL`，让检查与目标统一为非调试 `/MD`。

2. **直接把 `/fsanitize=address` 传给 CMake 链接 flags 无效。**
   - 现象：该配置在链接编译器检查程序时失败（退出码 1），`lld-link: error: could not open '/fsanitize=address': no such file or directory`。
   - 原因：本机 CMake 生成 Ninja 规则时直接调用 `lld-link.exe`，该选项是 clang-cl 驱动选项，lld-link 把它当输入文件。
   - 处理：按 `clang-cl -###` 的驱动链接行，在 `CMAKE_EXE_LINKER_FLAGS` / `CMAKE_SHARED_LINKER_FLAGS` 中显式传入 ASan 运行时库、`-include:__asan_seh_interceptor` 和 runtime thunk 的 `/wholearchive:`（即上文 `ASAN_LINK`）。

3. **覆盖 `CMAKE_CXX_FLAGS` 会丢失 clang-cl 默认 flags。**
   - 现象：只写 `/fsanitize=address -fsanitize-address-use-after-scope` 时，库与测试编译失败，例如 `error: cannot use 'try' with exceptions disabled`、`error: cannot use 'throw' with exceptions disabled`；build 退出码 1。
   - 原因：命令行 `-DCMAKE_CXX_FLAGS=...` 替换而非追加 CMake 的 clang-cl 默认 `/DWIN32 /D_WINDOWS /EHsc`，使异常被当作关闭。
   - 处理：在覆盖值中保留 `/DWIN32 /D_WINDOWS /EHsc`。这是配置方式问题，不是 `lib/` 源码缺陷（README 已要求启用 C++ 异常）。

4. **`ASAN_OPTIONS=detect_leaks=1` 在 Windows 上不受支持。**
   - 现象：ASan 首次运行（三个测试）均立即输出 `AddressSanitizer: detect_leaks is not supported on this platform.`；CTest 为 3 个全部 Failed（0% tests passed），CTest 退出码 8。直接运行 `captraw_kernel_smoke.exe` 时为退出码 1。
   - 原因：LLVM Windows ASan 动态运行时不支持 LeakSanitizer 的 `detect_leaks=1` 选项，并非测试断言失败或内存错误。
   - 处理：使用 `ASAN_OPTIONS=detect_leaks=0:halt_on_error=1` 重跑，3/3 通过（退出码 0）。另外在静态 ASan 构建上不设置 `ASAN_OPTIONS` 直接运行 `captraw_kernel_smoke.exe` 也通过（295 checks / 0 failures，退出码 0）。

5. **运行时 DLL 需要可搜索。**
   - ASan 动态运行时 DLL 不在 `C:\Program Files\LLVM\bin`，而在 `C:\Program Files\LLVM\lib\clang\23\lib\windows`。测试前已将该目录加入 `PATH`，因此本次未出现运行时 DLL 加载失败；复现时必须保留这一步。

## 未验证与限制

- 仅验证本机 Windows x64、LLVM 23.1.7（`clang-cl` + `lld-link`）、CMake 4.5.2、Ninja 1.13.2、MSVC BuildTools 14.44 库环境；未验证 POSIX/Linux/macOS、GCC、Apple Clang、MSVC 本轮重跑或其他工具链版本。
- Windows ASan 不支持 LeakSanitizer；泄漏检测未覆盖。未启用 UBSan、TSan、MSan 等其他 sanitizer。
- ASan 配置只用了 `RelWithDebInfo` + 非调试 `/MD` 运行库，`Release` + ASan、静态 CRT（`/MT`）、Debug CRT（`/MDd`）、Visual Studio 多配置生成器均未验证（其中 `/MDd` 已被 clang-cl ASan 明确拒绝）。
- `-fsanitize-address-use-after-scope` 已编译启用，但未对每一项 ASan 子选项做单独的正向/负向触发实验；除最小 use-after-free 正向探针外，未向 `lib/` 注入其他故障。
- 本报告只覆盖 `lib/` 内核 CTest；不涉及 Electron、原生 `native/`、macOS/ART 或产品级 E2E。

# 追加验证：DCP 元数据/查表与 ASan 模糊探针（2026-12-20，task wp6-dcp-asan）

- 树/任务：`tree-052443e3cb82dfae` / `wp6-dcp-asan`。
- 基线：CaptRAW 工作树 `HEAD` `8f1f230` 加未提交的当前 `lib/`（含新增 `lib/src/dcp_metadata.cpp`、`lib/src/dcp_tables.cpp`、`tests/dcp_metadata_smoke.cpp`、`tests/dcp_tables_smoke.cpp`）。本轮未修改 `lib/` 源码、测试或构建脚本；仓库内仅追加本节，未 commit/push。
- 工具版本与上一轮相同：clang-cl / lld-link 23.1.7、CMake 4.5.2、Ninja 1.13.2，MSVC BuildTools 14.44 环境由 `vcvars64.bat` 提供。ASan 运行时为 `C:\Program Files\LLVM\lib\clang\23\lib\windows\clang_rt.asan_dynamic-x86_64.dll`。
- 临时根目录：`%TEMP%\captraw-dcp-asan-wp6-20261220`（下分 `build-static`、`build-asan-static`、`build-asan-shared`、`fuzz`、`logs`）；验证后已按该明确路径清理，临时探针源码与二进制均未进入仓库。

## 本轮结论

- 当前 `lib/` 的 5 个 CTest 在无 sanitizer 静态、ASan 静态、ASan 共享内核三种配置下均 **5/5 通过**，测试进程与 CTest 退出码均为 0。
- ASan 本轮正常启用并运行；CTest 与模糊探针均未出现任何 AddressSanitizer 报告、崩溃或非零退出码。
- 独立 ASan 模糊探针共调用 `parseDcpMetadata` **108,596 次**（100,000 次主循环 + 8,596 次确定性系统化变异），覆盖全部 10 种 `DcpParseStatus`，其中 10,160 次返回 `Ok`；无 ASan 错误，探针退出码 0。
- 同一探针调用 `applyDcpTables` **20,000 次**（合法 metadata 变体 + 随机选项/像素），全部返回 `Ok`，无 ASan 错误，探针退出码 0。
- 未发现需要另开修复的源码或测试缺陷。本轮不需要调整上一轮记录的 ASan 环境方案。

## CTest 结果（5 个测试）

结果格式为“通过状态；checks / failures；直接运行退出码”。

| 配置 | 构建类型 / sanitizer | `captraw_kernel_smoke` | `captraw_module_loader_smoke` | `captraw_exposure_module_smoke` | `captraw_dcp_metadata_smoke` | `captraw_dcp_tables_smoke` | CTest | CTest 退出码 |
|---|---|---|---|---|---|---|---|---|
| 静态、无 sanitizer | `Release` / 无 | Passed；292 / 0；0 | Passed；91 / 0；— | Passed；1929 / 0；— | Passed；1691 / 0；— | Passed；9704 / 0；— | 5/5 | 0 |
| 静态、ASan | `RelWithDebInfo` / `address` + `use-after-scope` | Passed；292 / 0；0 | Passed；91 / 0；0 | Passed；1929 / 0；0 | Passed；1691 / 0；0 | Passed；9704 / 0；0 | 5/5 | 0 |
| 共享、ASan | `RelWithDebInfo` / `address` + `use-after-scope` | Passed；292 / 0；— | Passed；91 / 0；— | Passed；1929 / 0；— | Passed；1691 / 0；— | Passed；9704 / 0；— | 5/5 | 0 |

- CTest 用 `ctest --test-dir <build> --output-on-failure -V` 运行；ASan 静态配置另外直接运行了全部 5 个测试可执行文件（相同参数与环境），退出码依次均为 0。无 sanitizer 共享配置本轮未运行。
- 上述 checks 数与上一轮报告的数字不同（例如 kernel 292、exposure 1929，并新增了 metadata 1691 与 tables 9704），这是当前 `lib/` 的实际输出。
- `captraw_dcp_metadata_smoke` 在未提供外部 DCP 目录时会打印 `real DCP scan: skipped (pass a directory as argv[1] or set CAPTRAW_DCP_PROFILES_DIR)`，这是测试的可选扫描提示而非警告或失败；因此常规 CTest 的 1691 checks 不含真实 DCP 扫描。

### 额外：只读 ART 真实 DCP 语料扫描（ASan 静态配置）

- 只读语料：`C:\Users\He0xD\AppData\Local\Temp\captraw-art-r6\ART-1e0e12c62e4f329d30bb5624d62a23a663ffbe6b\data\dcpprofiles`，顶层共 160 个 `.dcp` 文件。
- 在 ASan 静态构建环境中设置 `CAPTRAW_DCP_PROFILES_DIR` 为该目录后运行 `captraw_dcp_metadata_smoke.exe`，输出：`real DCP scan: 160 files, 160 passed, 0 failed` 与 `captraw_dcp_metadata_smoke: 1852 checks, 0 failures`，退出码 0。
- 该扫描只读取语料，未写入 ART 目录；默认 CTest 未设置该变量，故上表 CTest 的 checks 仍为 1691。

## 本轮实际命令

复用上一节的环境前四行（`vcvars64.bat`、`ASAN_DIR`、`PATH`、`ASAN_OPTIONS=detect_leaks=0:halt_on_error=1`）与 `ASAN_LINK` 定义，只替换 `ROOT`。ASan 静态构建的新命令为：

```bat
set "ROOT=%TEMP%\captraw-dcp-asan-wp6-20261220"
call "C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\VC\Auxiliary\Build\vcvars64.bat"
set "ASAN_DIR=C:\Program Files\LLVM\lib\clang\23\lib\windows"
set "PATH=%ASAN_DIR%;C:\Program Files\LLVM\bin;C:\Program Files\CMake\bin;%PATH%"
set "ASAN_OPTIONS=detect_leaks=0:halt_on_error=1"
set "ASAN_LINK=/libpath:C:\PROGRA~1\LLVM\lib\clang\23\lib\windows C:\PROGRA~1\LLVM\lib\clang\23\lib\windows\clang_rt.asan_dynamic-x86_64.lib -include:__asan_seh_interceptor /wholearchive:C:\PROGRA~1\LLVM\lib\clang\23\lib\windows\clang_rt.asan_dynamic_runtime_thunk-x86_64.lib"
cmake -S lib -B "%ROOT%\build-asan-static" -G Ninja -DCMAKE_BUILD_TYPE=RelWithDebInfo ^
  -DCMAKE_CXX_COMPILER=clang-cl -DCMAKE_MSVC_RUNTIME_LIBRARY=MultiThreadedDLL -DBUILD_SHARED_LIBS=OFF ^
  "-DCMAKE_CXX_FLAGS=/DWIN32 /D_WINDOWS /EHsc /fsanitize=address -fsanitize-address-use-after-scope" ^
  "-DCMAKE_EXE_LINKER_FLAGS=%ASAN_LINK%" "-DCMAKE_SHARED_LINKER_FLAGS=%ASAN_LINK%"
cmake --build "%ROOT%\build-asan-static" --verbose
ctest --test-dir "%ROOT%\build-asan-static" --output-on-failure -V
```

- ASan 共享配置：与上面相同的环境、编译和链接 flags，仅将输出目录改为 `build-asan-shared`、把 `-DBUILD_SHARED_LIBS=OFF` 改为 `ON`。
- 无 sanitizer 静态配置：不设置 `ASAN_DIR`/`ASAN_OPTIONS`/`ASAN_LINK`，输出目录 `build-static`，使用 `-DCMAKE_BUILD_TYPE=Release -DCMAKE_CXX_COMPILER=clang-cl -DBUILD_SHARED_LIBS=OFF` 且不传 sanitizer flags。
- 临时脚本还向 `logs\asan-static-junit.xml`、`logs\asan-shared-junit.xml`、`logs\static-junit.xml` 写出了 JUnit XML，三个文件均为 5 个 `<testcase>`、无 `<failure>`。
- configure、build、ctest 在三种配置下退出码均为 0；日志中无编译/链接警告或 CMake 警告。

### 模糊探针的编译与运行

探针源码是本轮临时创建、未提交的 `%ROOT%\fuzz\dcp_fuzz.cpp`，链接 ASan 静态构建产出的 `captraw_dcp_tables.lib` 与 `captraw_dcp_metadata.lib`：

```bat
cd /d "%ROOT%\fuzz"
clang-cl /nologo /std:c++17 /EHsc /MD /Zi /O2 /W4 /permissive- ^
  /fsanitize=address -fsanitize-address-use-after-scope ^
  /I"C:\Users\He0xD\CodeBank\CaptRAW\lib\include" dcp_fuzz.cpp /Fe:dcp_fuzz.exe ^
  "%ROOT%\build-asan-static\captraw_dcp_tables.lib" ^
  "%ROOT%\build-asan-static\captraw_dcp_metadata.lib"
dcp_fuzz.exe --seed 0x5746503650435441 --parse-iters 100000 --table-iters 20000
```

探针进程最终输出 `FUZZ_EXIT=0`，命令行整体退出码 0。临时探针首次编译有一个仅属于探针自身的 `-Wc++11-narrowing` 错误（窄化初始化 `uint16_t`），加显式 `static_cast` 后以 `/W4 /permissive-` 零警告通过；与 `lib/` 无关。

## 独立 ASan 模糊探针结果

### `parseDcpMetadata` 模糊（内存安全 / 健壮性）

- 确定性种子：`0x5746503650435441`；主循环 100,000 次独立生成（每轮由 `splitmix64(seed ^ idx*常数)` 派生 RNG），另加 8,596 次确定性系统化调用，总计 **108,596 次** `parseDcpMetadata` 调用。全部完成，无崩溃、无 ASan 报告、无异常逃逸，探针退出码 0。
- 6 个内存构造的合法模板均先通过解析验证（`status=0(success)`）：3 个 100 字节最小 profile（小端 magic 42、小端 magic `0x4352`、大端 magic 42）、2 个 1,456 字节富模板（小端和大端 `0x4352`，覆盖全部 19 个已解析 tag 及 HueSatMap/LookTable/ToneCurve/编码/基线曝光）、1 个 380 字节 `2.5D` + sRGB 编码 + 两段线性 tone curve 模板。
- 主循环的 100,000 次组成：
  - 索引 0–19,999：**20,000** 次随机短字节（长度 0–1,024，5% 概率到 0–8,192）；
  - 索引 20,000–59,999：**40,000** 次合法模板的 1–5 步随机变异（字节改写/位翻转、U16/U32 边界值覆盖、截断、插入/删除、头字段 `byte order`/magic/IFD offset、IFD 项 tag/type/count/value 字段边界值、重复已知 tag 等）；
  - 索引 60,000–89,999：**30,000** 次结构化随机 IFD（随机有效/无效头、条目数、已知或未知 tag、随机或边界 type/count/value 偏移、随机 payload，并随机破坏头/计数）；
  - 索引 90,000–99,999：**10,000** 次定向字段变异（头/计数边界、单条目字段、重复 tag、按 12 字节项边界截断、追加尾部等）。
- 另外的 **8,596** 次系统化调用包括：空指针或非空零长度输入；6 个模板的每一个真前缀截断；头部每字节边界值；所有小端/大端 marker 组合；magic、IFD offset、entry count 的边界值（含 0、1、7、8、9、size±1、`0x7fffffff`、`0xffffffff` 等）；以及每个模板每个原始 IFD 条目的 tag/type/count/value 字段逐一替换为边界值。
- 状态分布（`bad_status=0`，全部落在公开枚举内）：

| DcpParseStatus | 次数 |
|---|---:|
| `Ok` | 10,160 |
| `InvalidArgument` | 2 |
| `InvalidHeader` | 34,673 |
| `InvalidIfd` | 10,454 |
| `DuplicateTag` | 13,549 |
| `InvalidTagType` | 6,297 |
| `InvalidTagCount` | 5,713 |
| `TagValueOutOfBounds` | 9,968 |
| `InvalidTagValue` | 4,440 |
| `MissingRequiredTag` | 13,340 |
| **合计** | **108,596** |

- 探针内置 `--dump-index K --dump-out PATH`，可用同一种子独立重新生成任意主循环索引的输入字节（本轮未触发失败，故未需要据此保存失败样本）。探针自身的计时：解析部分（系统化 + 主循环）elapsed 1,356 ms；外层墙钟约 6.2 s。

### `applyDcpTables` 随机合法输入（附加覆盖）

- 从上述富小端、富大端、2.5D 三个合法模板的解析结果得到 3 个 `DcpMetadata` 种子；各轮复制后随机执行合法结构变体：移除 LookTable/HueSatMap/ToneCurve/baseline exposure、替换为恒等 tone curve、切换 `srgb_gamma`。
- 每轮随机开关 `apply_baseline_exposure`/`apply_look_table`/`apply_tone_curve`/`apply_hue_sat_map`（第 17 的倍数为四阶段全开，第 23 的倍数为四阶段全关）；每 3 轮用 `makeHueSatMap(md, wb, pref)` 计算并传入 `options.hue_sat_base_table`（包括 HueSatMap 路径）；白平衡温度覆盖有限范围值及 `NaN`/±`Inf`/0/负值；preferred illuminant 覆盖 `-2,-1,0,1,2,3,7`。
- 每轮 RGB 像素从边界/特殊 float（±0、负值、0.5、65,534、65,535、65,535.5、±1e6、±`FLT_MAX`、±`Inf`、quiet `NaN`）、随机有限值或随机 32 位位模式中独立选取。
- **20,000** 次调用全部返回 `DcpTablesStatus::Ok`（`invalid_dimensions=0`、`data_size_mismatch=0`、`invalid_tone_curve=0`、`bad_status=0`）；无 AddressSanitizer 错误，探针退出码 0；tables 部分 elapsed 3,624 ms。因没有非 `Ok` 返回，错误路径的“RGB 位模式保持不变”检查未实际触发（`error_unchanged_violations=0`）。

### 本轮 ASan 生效证据

- `build-asan-static` 的构建日志显示库对象 `CMakeFiles\captraw_dcp_metadata.dir\src\dcp_metadata.cpp.obj` 与 `CMakeFiles\captraw_dcp_tables.dir\src\dcp_tables.cpp.obj` 的 clang-cl 编译行均含 `/DWIN32 /D_WINDOWS /EHsc /fsanitize=address -fsanitize-address-use-after-scope`。
- `dumpbin /dependents` 确认 ASan 静态构建的 5 个 smoke `.exe`、`captraw_exposure_module.dll`、`captraw_module_demo.dll` 以及模糊探针 `dcp_fuzz.exe` 都依赖 `clang_rt.asan_dynamic-x86_64.dll`。
- `dumpbin /imports` 在 `captraw_dcp_metadata_smoke.exe` 与 `dcp_fuzz.exe` 中均列出 `__asan_init`、`__asan_register_globals`、`__asan_unregister_globals`、`__asan_report_load1/2/4/8/16/_n`、`__asan_report_store1/2/4/8/16/_n` 等插桩符号。
- 本轮在临时目录重新运行最小 use-after-free 探针（同 `clang-cl` ASan flags 与运行环境）：输出 `ERROR: AddressSanitizer: heap-use-after-free`、`READ of size 4`、`ABORTING`，退出码 1；证明本轮的动态 ASan 运行时确实会拦截并报错。
- 在三种构建/测试日志、模糊探针日志与真实 DCP 扫描日志中检索，未出现 `AddressSanitizer`/`ERROR:`/`warning`/`error:`/`FAILED` 命中；真实扫描仅有正常的 `160 files, 160 passed, 0 failed` 摘要。

## 本轮未验证与限制

- 仅验证本机 Windows x64 + clang-cl/lld-link 23.1.7 + CMake 4.5.2 + Ninja 1.13.2；POSIX/Linux/macOS、GCC、Apple Clang、MSVC 重跑、其他编译器版本均未验证。
- Windows ASan 不支持 LeakSanitizer，泄漏未覆盖；未启用 UBSan/TSan/MSan，因此整数溢出等非 ASan 类 UB 不在覆盖范围内。
- 模糊探针是自写确定性随机/变异/结构化测试，不是覆盖率引导的 libFuzzer；100,000 次主循环 + 8,596 次系统化调用不是穷尽证明，输入最大 8,192 字节（系统化模板最大 1,456 字节）。未做长时间多 seed 运行。
- `applyDcpTables` 的 20,000 次只用了 3 个已解析合法 metadata 种子及合法变体/选项；未对任意损坏 metadata 做 tables 模糊，也未进行与 ART 的数值 oracle 比对（仅执行现有 CTest 的 smoke 断言）。
- 本轮 ASan 只测了静态/共享两种 ASan 配置和静态无 sanitizer 配置；未测共享无 sanitizer、Debug/`/MDd`、静态 CRT 或其他生成器。
- 真实 DCP 扫描只覆盖只读 ART 语料目录顶层 160 个 `.dcp`，不包含 DNG 内嵌 DCP 提取或其他语料，也不代表完整 ART 渲染一致性。

# Round 6：ColorTemp 与 DCP color matrix（2026-12-20，task wp6-r6-asan）

- 树/任务：`tree-052443e3cb82dfae` / `wp6-r6-asan`。
- 基线：CaptRAW 工作树 `HEAD` `8f1f230` 加未提交的当前 `lib/`（已新增 `captraw_colortemp`：`src/colortemp.cpp`、`include/captraw/colortemp.hpp`、`tests/colortemp_smoke.cpp`；`captraw_dcp_color`：`src/dcp_color.cpp`、`include/captraw/dcp_color.hpp`、`tests/dcp_color_smoke.cpp`，二者均为始终静态的 C++17 库）。本轮仅验证并追加本节，未修改 `lib/` 源码、测试或 `CMakeLists.txt`；未 commit/push。
- 工具/版本：clang-cl 23.1.7、lld-link 23.1.7、CMake 4.5.2、Ninja 1.13.2；MSVC BuildTools 14.44 环境通过 `vcvars64.bat` 提供。ASan 动态运行时：`C:\Program Files\LLVM\lib\clang\23\lib\windows\clang_rt.asan_dynamic-x86_64.dll`。
- 临时根目录：`%TEMP%\captraw-r6-asan-20261220`（`build-static`、`build-asan-static`、`build-asan-shared`、`logs`、`fuzz`）；结束后已按该明确路径清理，临时文件未进入仓库。

## 结论

- 当前 `lib/` 的 **7 个 CTest** 在三种 clang-cl 配置下均 **7/7 通过**：静态无 sanitizer（`Release`）、静态 ASan（`RelWithDebInfo`）、共享内核 ASan（`RelWithDebInfo`）。三套配置的 CTest 退出码均为 0；ASan 静态配置下直接运行全部 7 个测试可执行文件，退出码也均为 0。
- 三套配置共 21 次测试执行全部通过，**未出现任何 AddressSanitizer 报告、崩溃或测试失败**；ASan 下没有因本机环境失败的测试，未发现新的源码/测试缺陷。
- 三个配置下 clang-cl 均报告相同的 3 条非致命编译警告（来自新增 `dcp_color` 源码/测试，详见下文）；它们不是测试失败或 ASan 错误。

## 7 个测试的结果

| # | CTest / 可执行文件 | checks | failures | 静态无 sanitizer | 静态 ASan | 共享 ASan |
|---:|---|---:|---:|---|---|---|
| 1 | `captraw_kernel_smoke.exe` | 292 | 0 | Passed | Passed | Passed |
| 2 | `captraw_module_loader_smoke.exe` | 91 | 0 | Passed | Passed | Passed |
| 3 | `captraw_exposure_module_smoke.exe` | 1,929 | 0 | Passed | Passed | Passed |
| 4 | `captraw_dcp_metadata_smoke.exe` | 1,691 | 0 | Passed | Passed | Passed |
| 5 | `captraw_dcp_tables_smoke.exe` | 9,704 | 0 | Passed | Passed | Passed |
| 6 | `captraw_dcp_color_smoke.exe` | 922 | 0 | Passed | Passed | Passed |
| 7 | `captraw_colortemp_smoke.exe` | 54,080 | 0 | Passed | Passed | Passed |
|  | **合计** | **68,709** | **0** | **7/7** | **7/7** | **7/7** |

- 每个测试进程退出码均为 0（CTest 判定 Passed；ASan 静态配置另直接运行 7 个可执行文件复核，退出码依次全为 0）；三套配置的 CTest 总退出码均为 0，输出均为 `100% tests passed out of 7`。
- `captraw_dcp_metadata_smoke` 在默认 CTest 中仍打印可选的 `real DCP scan: skipped (pass a directory as argv[1] or set CAPTRAW_DCP_PROFILES_DIR)`；其 1,691 checks 与上一轮一致，不含额外 ART 语料扫描，本轮未重复该扫描。
- `captraw_colortemp_smoke` 额外打印了其数值诊断摘要（如 `roundtrip grid: 864 cases, worst |dT|=0.4463 K, ...`、`raw-multiplier temp/green reproduction: 216 cases, worst rel=0.00393`），最终仍为 `54080 checks, 0 failures`。
- CTest 的三个 JUnit 记录（`logs\static-junit.xml`、`logs\asan-static-junit.xml`、`logs\asan-shared-junit.xml`）均列出 7 个 `<testcase>` 且无 `<failure>`；构建与测试日志中检索 `AddressSanitizer`/`ERROR:`/`FAILED`/`error:` 无命中，仅出现下文 3 条 `warning:`。

## 与上一次 5 测试轮次（wp6-dcp-asan）的差异

- CTest 数由 **5 → 7**：新增第 6 项 `captraw_dcp_color_smoke`（`captraw_dcp_color`，922 checks）与第 7 项 `captraw_colortemp_smoke`（`captraw_colortemp`，54,080 checks）；两者均 0 failures，并在三种配置下通过。
- 原有 5 项测试的 checks 与失败数保持不变：kernel 292/0、module_loader 91/0、exposure 1,929/0、dcp_metadata 1,691/0、dcp_tables 9,704/0（上一轮合计 13,707 checks）。新增两项后三套配置各自合计 **68,709 checks / 0 failures**。
- 上一轮的独立 DCP metadata/tables 模糊探针及 ART 160 DCP 真实扫描本轮未重跑；本轮只执行当前 CTest 与 ASan 生效验证。构建产物由 5 个 smoke 可执行文件增加到 7 个，新增两个始终静态的 DCP color / ColorTemp 库目标及其 ASan 插桩对象。

## 本轮实际命令

沿用上两节已验证的 ASan 环境设置（`vcvars64.bat`、`ASAN_DIR`、`PATH`、`ASAN_OPTIONS=detect_leaks=0:halt_on_error=1` 与 `ASAN_LINK`），使用新的独立根目录：

```bat
set "ROOT=%TEMP%\captraw-r6-asan-20261220"
call "C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\VC\Auxiliary\Build\vcvars64.bat"
set "ASAN_DIR=C:\Program Files\LLVM\lib\clang\23\lib\windows"
set "PATH=%ASAN_DIR%;C:\Program Files\LLVM\bin;C:\Program Files\CMake\bin;%PATH%"
set "ASAN_OPTIONS=detect_leaks=0:halt_on_error=1"
set "ASAN_LINK=/libpath:C:\PROGRA~1\LLVM\lib\clang\23\lib\windows C:\PROGRA~1\LLVM\lib\clang\23\lib\windows\clang_rt.asan_dynamic-x86_64.lib -include:__asan_seh_interceptor /wholearchive:C:\PROGRA~1\LLVM\lib\clang\23\lib\windows\clang_rt.asan_dynamic_runtime_thunk-x86_64.lib"
cmake -S lib -B "%ROOT%\build-asan-static" -G Ninja -DCMAKE_BUILD_TYPE=RelWithDebInfo ^
  -DCMAKE_CXX_COMPILER=clang-cl -DCMAKE_MSVC_RUNTIME_LIBRARY=MultiThreadedDLL -DBUILD_SHARED_LIBS=OFF ^
  "-DCMAKE_CXX_FLAGS=/DWIN32 /D_WINDOWS /EHsc /fsanitize=address -fsanitize-address-use-after-scope" ^
  "-DCMAKE_EXE_LINKER_FLAGS=%ASAN_LINK%" "-DCMAKE_SHARED_LINKER_FLAGS=%ASAN_LINK%"
cmake --build "%ROOT%\build-asan-static" --verbose
ctest --test-dir "%ROOT%\build-asan-static" --output-on-failure -V
```

- 共享 ASan：相同环境、编译和链接 flags，输出目录改为 `%ROOT%\build-asan-shared`，`-DBUILD_SHARED_LIBS=ON`。
- 静态无 sanitizer：不设置 `ASAN_DIR`/`ASAN_OPTIONS`/`ASAN_LINK`，输出目录 `%ROOT%\build-static`，`-DCMAKE_BUILD_TYPE=Release -DCMAKE_CXX_COMPILER=clang-cl -DBUILD_SHARED_LIBS=OFF`，不传 sanitizer flags。
- 三套配置的 configure / build / ctest 退出码均为 0；临时脚本另为每套 CTest 写出 `--output-junit` XML。ASan 静态配置的直接运行命令由 7 个测试可执行文件组成，参数与 CTest 相同（module loader 传三个夹具 DLL 与 `lib/tests/module_demo.cpp`，exposure 传曝光模块 DLL，其余无参数）。

## ASan 本轮生效证据

- `build-asan-static` 的构建日志显示新增库源文件 `dcp_color.cpp` 与 `colortemp.cpp` 的 clang-cl 编译行含 `/DWIN32 /D_WINDOWS /EHsc /fsanitize=address -fsanitize-address-use-after-scope`；先前各库/模块/测试目标的编译行同样带这两个 sanitizer flags。
- `dumpbin /dependents` 确认：ASan 静态构建的 **7 个 smoke `.exe`**、`captraw_exposure_module.dll`、`captraw_module_demo.dll` 全部依赖 `clang_rt.asan_dynamic-x86_64.dll`；ASan 共享构建的 `captraw_dcp_color_smoke.exe`、`captraw_colortemp_smoke.exe` 与 `captraw_kernel.dll` 同样依赖该 DLL。
- `dumpbin /imports` 在 `captraw_dcp_color_smoke.exe` 与 `captraw_colortemp_smoke.exe` 中均列出 `__asan_init`、`__asan_register_globals`、`__asan_unregister_globals`、`__asan_report_load1/2/4/8/16/_n`、`__asan_report_store1/2/4/8/16/_n` 等插桩导入符号。
- 本轮在临时目录再次用相同 `clang-cl` ASan flags 编译并运行最小 use-after-free 正向探针（`%ROOT%\fuzz\asan_positive.cpp`）：输出 `ERROR: AddressSanitizer: heap-use-after-free`、`READ of size 4`、`ABORTING`，退出码 1；证明该动态 ASan 运行时在本轮环境确实能拦截内存错误。
- 三套构建/测试日志与 7 个测试的直接运行输出中没有 `AddressSanitizer` 报错（仅有下文 3 条编译警告）；正向探针日志中只有预期的 `heap-use-after-free` 报告。7 个测试的 ASan 输出全部为 0 failures。

## 本轮 clang-cl 编译警告（非 ASan 报告、非测试失败）

三套配置（静态无 sanitizer、静态 ASan、共享 ASan）的 clang-cl `/W4 /permissive-` 构建各出现且仅出现以下 3 条警告；均位于本轮新增的 DCP color 源码/测试，未阻止构建或测试，也未产生 ASan 报告。本轮未修改这些文件：

```text
C:\Users\He0xD\CodeBank\CaptRAW\lib\src\dcp_color.cpp(203,12): warning: variable 'last_dv' set but not used [-Wunused-but-set-variable]
C:\Users\He0xD\CodeBank\CaptRAW\lib\src\dcp_color.cpp(204,12): warning: variable 'last_du' set but not used [-Wunused-but-set-variable]
C:\Users\He0xD\CodeBank\CaptRAW\lib\tests\dcp_color_smoke.cpp(727,8): warning: unused function 'matrixWith' [-Wunused-function]
```

这些是 clang-cl 风格的未使用变量/未使用函数警告（`dcp_color.cpp` 的 `last_dv`/`last_du` 赋值后未读取；测试中的 `matrixWith` 未被调用），不是 sanitizer 诊断；是否需要清理由源码维护者另行决定。

## 本轮未验证与限制

- 仅验证本机 Windows x64 的 clang-cl/lld-link 23.1.7 + CMake 4.5.2 + Ninja 1.13.2 静态/共享 ASan 与静态无 sanitizer 配置；POSIX/Linux/macOS、GCC、Apple Clang、MSVC 本轮重跑及其他编译器版本未验证。
- Windows ASan 不支持 LeakSanitizer；泄漏未覆盖。未启用 UBSan/TSan/MSan；ASan 通过不代表所有未定义行为或逻辑正确性都被覆盖。
- 本轮没有为新增的 `ColorTemp`/`captraw_dcp_color` 编写新的随机模糊探针，也没有做其输出与 ART 的独立数值 oracle 对比；仅运行现有 `colortemp_smoke` 与 `dcp_color_smoke` 断言。
- 未重跑上一轮的 DCP metadata/tables 模糊探针与只读 ART 160 DCP 语料扫描；常规 CTest 中 metadata smoke 的可选扫描仍显示 skipped（其 1,691 checks 不含该扫描）。
- 未测共享无 sanitizer、Debug/`/MDd`（clang-cl ASan 本身不支持调试 CRT 链接）、静态 CRT、Visual Studio 多配置生成器，亦未涉及 Electron/GUI/产品打包链路。


## Round 6 后续（P3 修复后，2026-12-20）

上文 Round 6 的 68,709 checks 是 P3 修复前的实测快照。之后 dcp_tables 增加 59 checks（9704→9763，含恒等坏点测试）且 dcp_color 增加 10 checks（922→932，含 neutralToXy 溢出和 makeXyzCam 溢出的状态回归），当前 7 个测试合计 **68,778 checks**；MSVC 静态/共享 CTest 7/7 通过，clang-cl 单编 dcp_color 源/测试已无未使用警告。P3 改动为文档、测试、错误状态分类与未用变量清理，**本轮未在 P3 后重跑 ASan**；上文 ASan/探针结果只覆盖 P3 前代码。

# Round 7：含 DCP apply 的 8 测试（2026-12-20，task wp6-r7-asan）

- 树/任务：`tree-052443e3cb82dfae` / `wp6-r7-asan`。
- 基线：CaptRAW 工作树 `HEAD` `8f1f230` 加未提交的当前 `lib/`（新增始终静态的 `captraw_dcp_apply`：`src/dcp_apply.cpp`、`include/captraw/dcp_apply.hpp`、`tests/dcp_apply_smoke.cpp`，公共链接 `captraw_dcp_tables` 与 `captraw_dcp_color`；并包含上一节“Round 6 后续”记录的 P3 改动）。本轮仅验证并追加本节，未修改 `lib/` 源码、测试或 `CMakeLists.txt`；未 commit/push。
- 工具/版本：clang-cl 23.1.7、lld-link 23.1.7、CMake 4.5.2、Ninja 1.13.2；MSVC BuildTools 14.44 环境通过 `vcvars64.bat` 提供。ASan 动态运行时：`C:\Program Files\LLVM\lib\clang\23\lib\windows\clang_rt.asan_dynamic-x86_64.dll`。
- 临时根目录：`%TEMP%\captraw-r7-asan-20261220`（`build-static`、`build-asan-static`、`build-asan-shared`、`logs`、`fuzz`）；结束后已按该明确路径清理，临时文件未进入仓库。

## 结论

- 当前 `lib/` 的 **8 个 CTest** 在本轮三种 clang-cl 配置下均 **8/8 通过**：静态无 sanitizer（`Release`）、静态 ASan（`RelWithDebInfo`）、共享内核 ASan（`RelWithDebInfo`）。三套配置的 configure / build / ctest 退出码均为 0；ASan 静态配置下直接运行全部 8 个测试可执行文件，退出码也均为 0。
- 三套配置共 24 次 CTest 测试执行全部通过，**未出现任何 AddressSanitizer 报告、崩溃或测试失败**；ASan 下没有因本机环境失败的测试，未发现新的源码/测试缺陷。
- 三套配置下 clang-cl 均报告相同的 2 条非致命编译警告，均位于新增的 `tests/dcp_apply_smoke.cpp`（未使用函数）；它们不是测试失败、ASan 报告或生产库警告。上一节记录的 Round 6 三条警告（`dcp_color.cpp` 未用变量与 `dcp_color_smoke.cpp` 的 `matrixWith`）在本轮实际全量构建中已不再出现。

## 8 个测试的结果

| # | CTest / 可执行文件 | checks | failures | 静态无 sanitizer | 静态 ASan | 共享 ASan |
|---:|---|---:|---:|---|---|---|
| 1 | `captraw_kernel_smoke.exe` | 292 | 0 | Passed | Passed | Passed |
| 2 | `captraw_module_loader_smoke.exe` | 91 | 0 | Passed | Passed | Passed |
| 3 | `captraw_exposure_module_smoke.exe` | 1,929 | 0 | Passed | Passed | Passed |
| 4 | `captraw_dcp_metadata_smoke.exe` | 1,691 | 0 | Passed | Passed | Passed |
| 5 | `captraw_dcp_tables_smoke.exe` | 9,763 | 0 | Passed | Passed | Passed |
| 6 | `captraw_dcp_color_smoke.exe` | 932 | 0 | Passed | Passed | Passed |
| 7 | `captraw_colortemp_smoke.exe` | 54,080 | 0 | Passed | Passed | Passed |
| 8 | `captraw_dcp_apply_smoke.exe` | 1,162 | 0 | Passed | Passed | Passed |
|  | **合计** | **69,940** | **0** | **8/8** | **8/8** | **8/8** |

- 每个测试进程退出码均为 0（CTest 判定 Passed；ASan 静态配置另直接运行 8 个可执行文件复核，退出码依次全为 0）；三套配置的 CTest 总退出码均为 0，输出均为 `100% tests passed out of 8`。
- 新增 `captraw_dcp_apply_smoke` 三套配置均实际输出 `dcp_apply_smoke: 1162 checks, 0 failures`；本次全量构建共有 44 个 Ninja action（`[44/44]` 完成）。
- `captraw_dcp_metadata_smoke` 在默认 CTest 中仍打印可选的 `real DCP scan: skipped (pass a directory as argv[1] or set CAPTRAW_DCP_PROFILES_DIR)`；其 1,691 checks 不含额外 ART 语料扫描。本轮未向测试传入 ART 目录或设置 `CAPTRAW_DCP_PROFILES_DIR`，`captraw_dcp_apply_smoke` 的可选真实 profile 扫描同样未启用。
- 三个 JUnit 文件（`logs\static-junit.xml`、`logs\asan-static-junit.xml`、`logs\asan-shared-junit.xml`）各自包含 8 个 `<testcase>`、0 个 `<failure>`，名称顺序为 `captraw_kernel_smoke`、`captraw_module_loader_smoke`、`captraw_exposure_module_smoke`、`captraw_dcp_metadata_smoke`、`captraw_dcp_tables_smoke`、`captraw_dcp_color_smoke`、`captraw_colortemp_smoke`、`captraw_dcp_apply_smoke`。

## 与 Round 6（7 测试）及 P3 后续的差异

- CTest 数由 **7 → 8**：新增第 8 项 `captraw_dcp_apply_smoke`（`captraw_dcp_apply`，1,162 checks / 0 failures），在三种配置下均通过。
- 与 Round 6 原始快照（合计 68,709 checks）相比，现有测试计数也因 P3 后续发生的测试增补而变化：`captraw_dcp_tables_smoke` 9,704 → **9,763**（+59），`captraw_dcp_color_smoke` 922 → **932**（+10）。本轮实际测得当前 7 个旧测试合计 68,778 checks：
  - 7 个 Round 6 测试（当前版本）：292 + 91 + 1,929 + 1,691 + 9,763 + 932 + 54,080 = **68,778**；
  - 加入 `captraw_dcp_apply_smoke` 的 1,162 checks 后，8 个测试合计 **69,940 checks / 0 failures**。
- 上一节明确标注 P3 后尚未重跑 ASan；**本轮已对 P3 后的当前代码实际重跑三种 clang-cl 配置的构建与 CTest**，其中包括 `dcp_tables` 9,763 与 `dcp_color` 932 的新计数，以及新增的 `dcp_apply` 1,162 checks；全部通过且无 ASan 报告。
- 上一轮 Round 6 的 3 条警告在本轮当前源码下未复现；本轮只剩新增 `dcp_apply_smoke.cpp` 的 2 条警告（见下）。上一轮的 DCP 模糊探针与 ART 160 DCP 语料扫描本轮未重跑。

## 本轮实际命令

沿用前几节已验证的 ASan 环境设置（`vcvars64.bat`、`ASAN_DIR`、`PATH`、`ASAN_OPTIONS=detect_leaks=0:halt_on_error=1` 与 `ASAN_LINK`），使用新的独立根目录：

```bat
set "ROOT=%TEMP%\captraw-r7-asan-20261220"
call "C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\VC\Auxiliary\Build\vcvars64.bat"
set "ASAN_DIR=C:\Program Files\LLVM\lib\clang\23\lib\windows"
set "PATH=%ASAN_DIR%;C:\Program Files\LLVM\bin;C:\Program Files\CMake\bin;%PATH%"
set "ASAN_OPTIONS=detect_leaks=0:halt_on_error=1"
set "ASAN_LINK=/libpath:C:\PROGRA~1\LLVM\lib\clang\23\lib\windows C:\PROGRA~1\LLVM\lib\clang\23\lib\windows\clang_rt.asan_dynamic-x86_64.lib -include:__asan_seh_interceptor /wholearchive:C:\PROGRA~1\LLVM\lib\clang\23\lib\windows\clang_rt.asan_dynamic_runtime_thunk-x86_64.lib"
cmake -S lib -B "%ROOT%\build-asan-static" -G Ninja -DCMAKE_BUILD_TYPE=RelWithDebInfo ^
  -DCMAKE_CXX_COMPILER=clang-cl -DCMAKE_MSVC_RUNTIME_LIBRARY=MultiThreadedDLL -DBUILD_SHARED_LIBS=OFF ^
  "-DCMAKE_CXX_FLAGS=/DWIN32 /D_WINDOWS /EHsc /fsanitize=address -fsanitize-address-use-after-scope" ^
  "-DCMAKE_EXE_LINKER_FLAGS=%ASAN_LINK%" "-DCMAKE_SHARED_LINKER_FLAGS=%ASAN_LINK%"
cmake --build "%ROOT%\build-asan-static" --verbose
ctest --test-dir "%ROOT%\build-asan-static" --output-on-failure -V
```

- 共享 ASan：相同环境、编译和链接 flags，输出目录改为 `%ROOT%\build-asan-shared`，`-DBUILD_SHARED_LIBS=ON`。
- 静态无 sanitizer：不设置 `ASAN_DIR`/`ASAN_OPTIONS`/`ASAN_LINK`，输出目录 `%ROOT%\build-static`，`-DCMAKE_BUILD_TYPE=Release -DCMAKE_CXX_COMPILER=clang-cl -DBUILD_SHARED_LIBS=OFF`，不传 sanitizer flags。
- 临时脚本另为每套 CTest 写出 `--output-junit` XML；ASan 静态配置下用与 CTest 相同参数直接运行全部 8 个可执行文件（module loader 传三个夹具 DLL 与 `lib/tests/module_demo.cpp`，exposure 传曝光模块 DLL，其余无参数），退出码全为 0。

## ASan 本轮生效证据

- `build-asan-static` 构建日志显示新库源文件 `CMakeFiles\captraw_dcp_apply.dir\src\dcp_apply.cpp.obj` 的 clang-cl 编译行含 `/DWIN32 /D_WINDOWS /EHsc /fsanitize=address -fsanitize-address-use-after-scope`；同时当前 `dcp_color.cpp`、`colortemp.cpp` 及其他库/模块/测试目标在相同全局 flags 下编译。
- `dumpbin /dependents` 确认：ASan 静态构建的 **8 个 smoke `.exe`**、`captraw_exposure_module.dll`、`captraw_module_demo.dll` 全部依赖 `clang_rt.asan_dynamic-x86_64.dll`；ASan 共享构建的 `captraw_dcp_apply_smoke.exe` 与 `captraw_kernel.dll` 同样依赖该 DLL。
- `dumpbin /imports` 在 `captraw_dcp_apply_smoke.exe` 中列出 `__asan_init`、`__asan_register_globals`、`__asan_unregister_globals`、`__asan_report_load1/2/4/8/16/_n`、`__asan_report_store1/2/4/8/16/_n` 等插桩导入符号。
- 本轮在临时目录再次用相同 `clang-cl` ASan flags 编译并运行最小 use-after-free 正向探针（`%ROOT%\fuzz\asan_positive.cpp`）：输出 `ERROR: AddressSanitizer: heap-use-after-free`、`READ of size 4`、`ABORTING`，退出码 1；证明该动态 ASan 运行时在本轮环境确实能拦截内存错误。
- 三套构建/测试日志与 8 个测试的直接运行输出中均无 `AddressSanitizer`/`ERROR:`/`FAILED`/`error:` 命中（仅下文 2 条 `warning:`）；正向探针日志中只有预期的 `heap-use-after-free` 报告。8 个测试的 ASan 输出全部为 0 failures。

## 本轮 clang-cl 编译警告（非 ASan 报告、非测试失败）

三套配置（静态无 sanitizer、静态 ASan、共享 ASan）的 clang-cl `/W4 /permissive-` 构建各出现且仅出现以下 2 条警告；均位于本轮新增的测试文件 `tests/dcp_apply_smoke.cpp`，无生产库编译警告，未阻止构建或测试，也未产生 ASan 报告。本轮未修改该文件：

```text
C:\Users\He0xD\CodeBank\CaptRAW\lib\tests\dcp_apply_smoke.cpp(184,8): warning: unused function 'asMatrix' [-Wunused-function]
C:\Users\He0xD\CodeBank\CaptRAW\lib\tests\dcp_apply_smoke.cpp(668,8): warning: unused function 'tripleOf' [-Wunused-function]
```

这 2 条是 clang-cl 风格测试辅助函数未被调用的警告，不是 sanitizer 诊断；是否需要清理由源码维护者另行决定。上一节记录的 3 条 Round 6 警告（`lib/src/dcp_color.cpp` 203/204 的 `last_dv`/`last_du`，`lib/tests/dcp_color_smoke.cpp` 727 的 `matrixWith`）在本轮全量构建日志中未出现。

## 本轮未验证与限制

- 仅验证本机 Windows x64 的 clang-cl/lld-link 23.1.7 + CMake 4.5.2 + Ninja 1.13.2：静态无 sanitizer、静态 ASan、共享 ASan；POSIX/Linux/macOS、GCC、Apple Clang、MSVC 本轮重跑及其他编译器版本未验证。
- Windows ASan 不支持 LeakSanitizer；泄漏未覆盖。未启用 UBSan/TSan/MSan；ASan 通过不代表所有未定义行为或逻辑正确性都被覆盖。
- 本轮没有为新增 `captraw_dcp_apply`/`dcp_apply_smoke` 编写新的随机或定向模糊探针，也没有重跑上一轮 DCP metadata/tables 的模糊探针对当前 P3 后代码的覆盖，亦未做 `dcp_apply` 输出与 ART 的独立数值 oracle 比对；仅执行现有 CTest 断言。
- 本轮未传入 ART 真实 DCP 语料目录，`dcp_metadata_smoke` 仍显示可选扫描 skipped，`dcp_apply_smoke` 的可选真实 profile 扫描未启用。
- 未测共享无 sanitizer、Debug/`/MDd`（clang-cl ASan 不支持调试 CRT 链接）、静态 CRT、Visual Studio 多配置生成器，亦未涉及 Electron/GUI/产品打包链路。


## Round 7 后续（P3/DNG 用例后，2026-12-20）

上文 Round 7 的 69,940 checks 是 apply P3 与 DNG 用例之前的快照。之后 dcp_metadata smoke 加 746 checks（1691→2437；真实 160 DCP 扫描 2598），dcp_apply smoke 加 58 checks（1162→1220；真实扫描 1700），当前 8 个测试默认合成合计 **70,744 checks**、带真实 DCP 扫描 **71,385 checks**，root MSVC 8/8 通过且 0 failures。DNG 用例后仅单独以 clang-cl ASan 跑过 dcp_metadata smoke（纯合成 2437/0），未重跑全套 ASan；apply P3 之后也未重跑全套 ASan。

# Round 11：9 测试含 tonecurve（2026-12-20，task wp3-r11-asan）

- 树/任务：`tree-052443e3cb82dfae` / `wp3-r11-asan`。
- 基线：CaptRAW 工作树 `HEAD` `8f1f230` 加未提交的当前 `lib/`（新增始终共享的 `captraw_tonecurve_module`：`modules/tonecurve/tonecurve_module.cpp`，链接 `captraw_kernel` 与静态 `captraw_dcp_tables`；新增第 9 个测试 `captraw_tonecurve_module_smoke`：`tests/tonecurve_module_smoke.cpp`；并含上一节“Round 7 后续”记录的 P3/DNG 用例改动）。本轮仅验证并追加本节，未修改 `lib/` 源码、测试或 `CMakeLists.txt`；未 commit/push。
- 工具/日期：2026-12-20；clang-cl 23.1.7、lld-link 23.1.7、CMake 4.5.2、Ninja 1.13.2；MSVC BuildTools 14.44 环境通过 `vcvars64.bat` 提供。ASan 动态运行时：`C:\Program Files\LLVM\lib\clang\23\lib\windows\clang_rt.asan_dynamic-x86_64.dll`。
- 临时根目录：`%TEMP%\captraw-r11-asan-20261220`（`build-static`、`build-asan-static`、`build-asan-shared`、`logs`、`fuzz`）；结束后已按该明确路径清理，临时文件未进入仓库。

## 结论

- 当前 `lib/` 的 **9 个 CTest** 在本轮三种 clang-cl 配置下均 **9/9 通过**：静态无 sanitizer（`Release`）、静态 ASan（`RelWithDebInfo`）、共享内核 ASan（`RelWithDebInfo`）。三套配置的 configure / build / ctest 退出码均为 0；ASan 静态配置下直接运行全部 9 个测试可执行文件，退出码也均为 0。
- 三套配置共 27 次 CTest 测试执行全部通过，**未出现任何 AddressSanitizer 报告、崩溃或测试失败**；ASan 下没有因本机环境失败的测试，未发现新的源码/测试缺陷。
- 三套配置的 clang-cl `/W4 /permissive-` 构建日志中**没有任何 `warning:`**，包括上一节 Round 7 记录的 `tests/dcp_apply_smoke.cpp` 两条警告；本轮零编译警告、零非致命诊断。

## 9 个测试的结果

| # | CTest / 可执行文件 | checks | failures | 静态无 sanitizer | 静态 ASan | 共享 ASan |
|---:|---|---:|---:|---|---|---|
| 1 | `captraw_kernel_smoke.exe` | 292 | 0 | Passed | Passed | Passed |
| 2 | `captraw_module_loader_smoke.exe` | 91 | 0 | Passed | Passed | Passed |
| 3 | `captraw_exposure_module_smoke.exe` | 1,929 | 0 | Passed | Passed | Passed |
| 4 | `captraw_tonecurve_module_smoke.exe` | 2,357 | 0 | Passed | Passed | Passed |
| 5 | `captraw_dcp_metadata_smoke.exe` | 2,437 | 0 | Passed | Passed | Passed |
| 6 | `captraw_dcp_tables_smoke.exe` | 9,763 | 0 | Passed | Passed | Passed |
| 7 | `captraw_dcp_color_smoke.exe` | 932 | 0 | Passed | Passed | Passed |
| 8 | `captraw_colortemp_smoke.exe` | 54,080 | 0 | Passed | Passed | Passed |
| 9 | `captraw_dcp_apply_smoke.exe` | 1,220 | 0 | Passed | Passed | Passed |
|  | **合计** | **73,101** | **0** | **9/9** | **9/9** | **9/9** |

- 每个测试进程退出码均为 0（CTest 判定 Passed；ASan 静态配置另直接运行 9 个可执行文件复核，退出码依次全为 0）；三套配置的 CTest 总退出码均为 0，输出均为 `100% tests passed out of 9`。
- 新增第 4 项 `captraw_tonecurve_module_smoke` 在 CTest 中通过 `$<TARGET_FILE:captraw_tonecurve_module>` 传入实际模块 DLL 路径，三套配置均实际输出 `captraw_tonecurve_module_smoke: 2357 checks, 0 failures`；ASan 静态与共享 ASan 下模块 DLL 均带 ASan 插桩。
- 本次 ASan 静态全量构建共 **48 个 Ninja action**（`[48/48]` 完成）。三个 JUnit 文件（`logs\static-junit.xml`、`logs\asan-static-junit.xml`、`logs\asan-shared-junit.xml`）各自包含 9 个 `<testcase>`、0 个 `<failure>`，顺序为 kernel、module_loader、exposure、tonecurve_module、dcp_metadata、dcp_tables、dcp_color、colortemp、dcp_apply。
- `captraw_dcp_metadata_smoke` 默认 CTest 仍打印可选的 `real DCP scan: skipped (pass a directory as argv[1] or set CAPTRAW_DCP_PROFILES_DIR)`；其 2,437 checks 为合成用例计数，不含可选 ART 语料扫描。本轮未传入 ART 目录或设置 `CAPTRAW_DCP_PROFILES_DIR`，`captraw_dcp_apply_smoke` 的可选真实 profile 扫描同样未启用。

## 与 Round 7（8 测试、69,940 checks）的对比

- CTest 数由 **8 → 9**：新增 `captraw_tonecurve_module_smoke`（2,357 checks / 0 failures），在三种配置下通过。
- 当前 9 项 checks 明细与 Round 7 快照的差异：
  - 新增 `captraw_tonecurve_module_smoke`：**+2,357**；
  - `captraw_dcp_metadata_smoke` 1,691 → **2,437**（**+746**，DNG 用例；与“Round 7 后续”一致）；
  - `captraw_dcp_apply_smoke` 1,162 → **1,220**（**+58**，apply P3 用例）；
  - 其余 6 项不变：kernel 292、module_loader 91、exposure 1,929、dcp_tables 9,763、dcp_color 932、colortemp 54,080。
- 合计由 Round 7 的 **69,940 → 73,101 checks**（差值 **+3,161** = 2,357 + 746 + 58），全部 0 failures。与“Round 7 后续”记录的 8 测试默认合成合计 70,744 加 tonecurve 2,357 后同样为 73,101。
- “Round 7 后续”说明 P3/DNG 改动后尚未重跑全套 ASan；**本轮已对当前（含 P3/DNG 用例与 tonecurve 模块）的完整 9 测试库实际重跑三种 clang-cl 配置**，并包含新增模块 DLL 的加载/执行路径。Round 7 的两条 clang-cl 警告本轮全量日志中未再出现。

## 本轮实际命令

沿用前几节已验证的 ASan 环境设置（`vcvars64.bat`、`ASAN_DIR`、`PATH`、`ASAN_OPTIONS=detect_leaks=0:halt_on_error=1` 与 `ASAN_LINK`），使用新的独立根目录：

```bat
set "ROOT=%TEMP%\captraw-r11-asan-20261220"
call "C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\VC\Auxiliary\Build\vcvars64.bat"
set "ASAN_DIR=C:\Program Files\LLVM\lib\clang\23\lib\windows"
set "PATH=%ASAN_DIR%;C:\Program Files\LLVM\bin;C:\Program Files\CMake\bin;%PATH%"
set "ASAN_OPTIONS=detect_leaks=0:halt_on_error=1"
set "ASAN_LINK=/libpath:C:\PROGRA~1\LLVM\lib\clang\23\lib\windows C:\PROGRA~1\LLVM\lib\clang\23\lib\windows\clang_rt.asan_dynamic-x86_64.lib -include:__asan_seh_interceptor /wholearchive:C:\PROGRA~1\LLVM\lib\clang\23\lib\windows\clang_rt.asan_dynamic_runtime_thunk-x86_64.lib"
cmake -S lib -B "%ROOT%\build-asan-static" -G Ninja -DCMAKE_BUILD_TYPE=RelWithDebInfo ^
  -DCMAKE_CXX_COMPILER=clang-cl -DCMAKE_MSVC_RUNTIME_LIBRARY=MultiThreadedDLL -DBUILD_SHARED_LIBS=OFF ^
  "-DCMAKE_CXX_FLAGS=/DWIN32 /D_WINDOWS /EHsc /fsanitize=address -fsanitize-address-use-after-scope" ^
  "-DCMAKE_EXE_LINKER_FLAGS=%ASAN_LINK%" "-DCMAKE_SHARED_LINKER_FLAGS=%ASAN_LINK%"
cmake --build "%ROOT%\build-asan-static" --verbose
ctest --test-dir "%ROOT%\build-asan-static" --output-on-failure -V
```

- 共享 ASan：相同环境、编译和链接 flags，输出目录改为 `%ROOT%\build-asan-shared`，`-DBUILD_SHARED_LIBS=ON`。
- 静态无 sanitizer：不设置 `ASAN_DIR`/`ASAN_OPTIONS`/`ASAN_LINK`，输出目录 `%ROOT%\build-static`，`-DCMAKE_BUILD_TYPE=Release -DCMAKE_CXX_COMPILER=clang-cl -DBUILD_SHARED_LIBS=OFF`，不传 sanitizer flags。
- 临时脚本另为每套 CTest 写出 `--output-junit` XML；ASan 静态配置下用与 CTest 相同参数直接运行全部 9 个可执行文件（module loader 传三个夹具 DLL 与 `lib/tests/module_demo.cpp`，exposure 传曝光模块 DLL，tonecurve 传 `captraw_tonecurve_module.dll`，其余无参数），退出码全为 0。

## ASan 本轮生效证据

- `build-asan-static` 构建日志显示新模块源文件 `CMakeFiles\captraw_tonecurve_module.dir\modules\tonecurve\tonecurve_module.cpp.obj` 的 clang-cl 编译行含 `/DWIN32 /D_WINDOWS /EHsc /fsanitize=address -fsanitize-address-use-after-scope`；全局 flags 同样作用于其余库、模块与测试目标。
- `dumpbin /dependents` 确认：ASan 静态构建的 **9 个 smoke `.exe`**、`captraw_exposure_module.dll`、**`captraw_tonecurve_module.dll`**、`captraw_module_demo.dll` 全部依赖 `clang_rt.asan_dynamic-x86_64.dll`；ASan 共享构建的 `captraw_tonecurve_module_smoke.exe`、`captraw_tonecurve_module.dll` 与 `captraw_kernel.dll` 同样依赖该 DLL。
- `dumpbin /imports` 在 `captraw_tonecurve_module_smoke.exe` 中列出 `__asan_init`、`__asan_register_globals`、`__asan_unregister_globals`、`__asan_report_load1/4/8/_n`、`__asan_report_store1/2/4/8/_n` 等插桩导入符号。
- 本轮在临时目录再次用相同 `clang-cl` ASan flags 编译并运行最小 use-after-free 正向探针（`%ROOT%\fuzz\asan_positive.cpp`）：输出 `ERROR: AddressSanitizer: heap-use-after-free`、`READ of size 4`、`ABORTING`，退出码 1；证明该动态 ASan 运行时在本轮环境确实能拦截内存错误。
- 三套构建/测试日志与 9 个测试的直接运行输出中均无 `AddressSanitizer`/`ERROR:`/`FAILED`/`error:`/`warning:` 命中；正向探针日志中只有预期的 `heap-use-after-free` 报告。9 个测试的 ASan 输出全部为 0 failures。

## 本轮 clang-cl 编译警告

本轮无编译警告：三套配置（静态无 sanitizer、静态 ASan、共享 ASan）的构建日志中 `warning:` 命中数均为 0。上一节 Round 7 记录的 `tests/dcp_apply_smoke.cpp` 两条 `-Wunused-function` 警告（`asMatrix`、`tripleOf`）在当前全量构建中不再出现；新增 `tonecurve_module.cpp` / `tonecurve_module_smoke.cpp` 也未产生警告。

## 本轮未验证与限制

- 仅验证本机 Windows x64 的 clang-cl/lld-link 23.1.7 + CMake 4.5.2 + Ninja 1.13.2 静态无 sanitizer、静态 ASan、共享 ASan 三套；POSIX/Linux/macOS、GCC、Apple Clang、MSVC 本轮重跑及其他编译器版本未验证。
- Windows ASan 不支持 LeakSanitizer；泄漏未覆盖。未启用 UBSan/TSan/MSan；ASan 通过不代表所有未定义行为、数值精度或逻辑正确性都被覆盖。
- 本轮没有为 `tonecurve_module` 或当前 P3/DNG 后代码编写新的模糊探针，也未在 P3/DNG 后重跑此前的 DCP metadata/tables/apply 模糊探针；仅执行现有 9 个 CTest 断言。`captraw_tonecurve_module_smoke` 的数值/ART 兼容性以测试自身断言为准，本轮未做额外的独立 ART oracle 对比。
- 本轮未传入 ART 真实 DCP 语料目录：`dcp_metadata_smoke` 的 2,437 checks 与 `dcp_apply_smoke` 的 1,220 checks 均为默认合成用例，可选真实 DCP/profile 扫描未启用（因此 73,101 不含真实语料扫描追加的 checks）。
- 未测共享无 sanitizer、Debug/`/MDd`（clang-cl ASan 不支持调试 CRT 链接）、静态 CRT、Visual Studio 多配置生成器，亦未涉及 Electron/GUI/产品打包链路。


## Round 11 后续（F1 数值守卫后，2026-12-20）

上文 Round 11 的 73,101 checks 是修复 `AdobeToneCurve::build` 非有限 LUT 之前快照。之后 dcp_tables smoke 增加 675 checks（9763→10438），当前 9 个测试默认合成合计 **73,776 checks**、带真实 160 DCP 扫描 **74,417 checks**；root MSVC 静态 9/9 通过。F1 修复后未重跑 Clang/ASan；上文 9/9 ASan 结果覆盖修复前代码。

# Round 13：10 测试含 whitebalance（含 F1 守卫）（2026-12-20，task wp3-r13-asan）

- 树/任务：`tree-052443e3cb82dfae` / `wp3-r13-asan`。
- 基线：CaptRAW 工作树 `HEAD` `8f1f230` 加未提交的当前 `lib/`。相对 Round 11 已验证状态的变化：F1 修复 `AdobeToneCurve::build` 对非有限样条 `ypp`/LUT 的守卫（`src/dcp_tables.cpp`、`include/captraw/dcp_tables.hpp`；`tests/dcp_tables_smoke.cpp` 新增坏曲线回归）；新增第三个模块 `captraw_whitebalance_module`（`modules/whitebalance/whitebalance_module.cpp`，始终 `SHARED`，链接 `captraw_kernel` 与静态 `captraw_colortemp`）及第 10 个测试 `captraw_whitebalance_module_smoke`（`tests/whitebalance_module_smoke.cpp`）。本轮仅验证并追加本节，未修改 `lib/` 源码、测试或 `CMakeLists.txt`；未 commit/push。
- 工具/日期：2026-12-20；clang-cl 23.1.7、lld-link 23.1.7、CMake 4.5.2、Ninja 1.13.2；MSVC BuildTools 14.44 环境通过 `vcvars64.bat` 提供。ASan 动态运行时：`C:\Program Files\LLVM\lib\clang\23\lib\windows\clang_rt.asan_dynamic-x86_64.dll`。
- 临时根目录：`%TEMP%\captraw-r13-asan-20261220`（`build-static`、`build-asan-static`、`build-asan-shared`、`logs`、`fuzz`）；结束后已按该明确路径清理，临时文件未进入仓库。

## 结论

- 当前 `lib/` 的 **10 个 CTest** 在本轮三种 clang-cl 配置下均 **10/10 通过**：静态无 sanitizer（`Release`）、静态 ASan（`RelWithDebInfo`）、共享内核 ASan（`RelWithDebInfo`）。三套配置的 configure / build / ctest 退出码均为 0；ASan 静态配置下直接运行全部 10 个测试可执行文件，退出码也均为 0。
- 三套配置共 30 次 CTest 测试执行全部通过，**未出现任何 AddressSanitizer 报告、崩溃或测试失败**；ASan 下没有因本机环境失败的测试，`dcp_tables` 新 F1 守卫、`tonecurve`/`whitebalance` 模块及任何测试均未发现真实问题。
- 默认合成用例合计 **76,497 checks / 0 failures**，与任务给出的预期一致。
- 三套配置的 clang-cl `/W4 /permissive-` 构建均出现且仅出现 **1 条非致命编译警告**：新增 `tests/whitebalance_module_smoke.cpp` 的未使用局部变量 `full_roi`（详见下文）；无生产库编译警告，不是测试失败或 ASan 诊断。

## 10 个测试的结果

| # | CTest / 可执行文件 | checks | failures | 静态无 sanitizer | 静态 ASan | 共享 ASan |
|---:|---|---:|---:|---|---|---|
| 1 | `captraw_kernel_smoke.exe` | 292 | 0 | Passed | Passed | Passed |
| 2 | `captraw_module_loader_smoke.exe` | 91 | 0 | Passed | Passed | Passed |
| 3 | `captraw_exposure_module_smoke.exe` | 1,929 | 0 | Passed | Passed | Passed |
| 4 | `captraw_tonecurve_module_smoke.exe` | 2,357 | 0 | Passed | Passed | Passed |
| 5 | `captraw_whitebalance_module_smoke.exe` | 2,721 | 0 | Passed | Passed | Passed |
| 6 | `captraw_dcp_metadata_smoke.exe` | 2,437 | 0 | Passed | Passed | Passed |
| 7 | `captraw_dcp_tables_smoke.exe` | 10,438 | 0 | Passed | Passed | Passed |
| 8 | `captraw_dcp_color_smoke.exe` | 932 | 0 | Passed | Passed | Passed |
| 9 | `captraw_colortemp_smoke.exe` | 54,080 | 0 | Passed | Passed | Passed |
| 10 | `captraw_dcp_apply_smoke.exe` | 1,220 | 0 | Passed | Passed | Passed |
|  | **合计** | **76,497** | **0** | **10/10** | **10/10** | **10/10** |

- 每个测试进程退出码均为 0（CTest 逐项判定 Passed；ASan 静态配置另直接运行 10 个可执行文件复核，退出码依次全为 0）；三套配置的 CTest 总退出码均为 0，输出均为 `100% tests passed out of 10`。
- 新增第 5 项 `captraw_whitebalance_module_smoke` 在 CTest 中通过 `$<TARGET_FILE:captraw_whitebalance_module>` 传入实际模块 DLL 路径，三套配置均输出 `captraw_whitebalance_module_smoke: 2721 checks, 0 failures`；第 4 项 `captraw_tonecurve_module_smoke` 仍传 `captraw_tonecurve_module.dll`，输出 2,357 checks / 0 failures。
- F1 修复后的 `captraw_dcp_tables_smoke` 三套配置均输出 `captraw_dcp_tables_smoke: 10438 checks, 0 failures`，包含新增坏曲线回归。
- ASan 静态全量构建共 **52 个 Ninja action**（`[52/52]` 完成）。三个 JUnit 文件（`logs\static-junit.xml`、`logs\asan-static-junit.xml`、`logs\asan-shared-junit.xml`）各自包含 10 个 `<testcase>`、0 个 `<failure>`，顺序为 kernel、module_loader、exposure、tonecurve_module、whitebalance_module、dcp_metadata、dcp_tables、dcp_color、colortemp、dcp_apply。
- `captraw_dcp_metadata_smoke` 默认 CTest 仍打印可选的 `real DCP scan: skipped (pass a directory as argv[1] or set CAPTRAW_DCP_PROFILES_DIR)`；其 2,437 checks 与 `captraw_dcp_apply_smoke` 的 1,220 checks 都是默认合成用例。本轮未传入 ART 目录或设置环境变量，真实 160 DCP/profile 扫描未启用，**76,497 是默认 CTest 实测合计**；按既有扫描增量推算的 77,138 本轮未实测，不列为结果。

## 与 Round 11（9 测试、73,101 checks）的对比

- CTest 数由 **9 → 10**：新增始终共享的第 5 项 `captraw_whitebalance_module_smoke`（2,721 checks / 0 failures），在三种配置下通过。
- 当前 10 项与 Round 11 快照的差异：
  - 新增 `captraw_whitebalance_module_smoke`：**+2,721**；
  - `captraw_dcp_tables_smoke` 9,763 → **10,438**（**+675**，F1 非有限 `ypp`/LUT 守卫与坏曲线回归）；
  - 其余 8 项不变：kernel 292、module_loader 91、exposure 1,929、tonecurve_module 2,357、dcp_metadata 2,437、dcp_color 932、colortemp 54,080、dcp_apply 1,220。
- 合计由 Round 11 的 **73,101 → 76,497 checks**（差值 **+3,396** = 2,721 + 675），全部 0 failures。与上一节“Round 11 后续”推算的 9 测试默认合计 73,776 加 whitebalance 2,721 后同为 76,497。
- “Round 11 后续”说明 F1 修复后尚未重跑 Clang/ASan；**本轮已对含 F1 守卫与白平衡模块的当前完整 10 测试库实际重跑三种 clang-cl 配置**，包括 `dcp_tables` 10,438 checks 及白平衡模块 DLL 的加载/执行路径。Round 11 的零编译警告状态相对当前源码新增了下方 1 条测试警告。

## 本轮实际命令

沿用前几节已验证的 ASan 环境设置（`vcvars64.bat`、`ASAN_DIR`、`PATH`、`ASAN_OPTIONS=detect_leaks=0:halt_on_error=1` 与 `ASAN_LINK`），使用新的独立根目录：

```bat
set "ROOT=%TEMP%\captraw-r13-asan-20261220"
call "C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\VC\Auxiliary\Build\vcvars64.bat"
set "ASAN_DIR=C:\Program Files\LLVM\lib\clang\23\lib\windows"
set "PATH=%ASAN_DIR%;C:\Program Files\LLVM\bin;C:\Program Files\CMake\bin;%PATH%"
set "ASAN_OPTIONS=detect_leaks=0:halt_on_error=1"
set "ASAN_LINK=/libpath:C:\PROGRA~1\LLVM\lib\clang\23\lib\windows C:\PROGRA~1\LLVM\lib\clang\23\lib\windows\clang_rt.asan_dynamic-x86_64.lib -include:__asan_seh_interceptor /wholearchive:C:\PROGRA~1\LLVM\lib\clang\23\lib\windows\clang_rt.asan_dynamic_runtime_thunk-x86_64.lib"
cmake -S lib -B "%ROOT%\build-asan-static" -G Ninja -DCMAKE_BUILD_TYPE=RelWithDebInfo ^
  -DCMAKE_CXX_COMPILER=clang-cl -DCMAKE_MSVC_RUNTIME_LIBRARY=MultiThreadedDLL -DBUILD_SHARED_LIBS=OFF ^
  "-DCMAKE_CXX_FLAGS=/DWIN32 /D_WINDOWS /EHsc /fsanitize=address -fsanitize-address-use-after-scope" ^
  "-DCMAKE_EXE_LINKER_FLAGS=%ASAN_LINK%" "-DCMAKE_SHARED_LINKER_FLAGS=%ASAN_LINK%"
cmake --build "%ROOT%\build-asan-static" --verbose
ctest --test-dir "%ROOT%\build-asan-static" --output-on-failure -V
```

- 共享 ASan：相同环境、编译和链接 flags，输出目录改为 `%ROOT%\build-asan-shared`，`-DBUILD_SHARED_LIBS=ON`。
- 静态无 sanitizer：不设置 `ASAN_DIR`/`ASAN_OPTIONS`/`ASAN_LINK`，输出目录 `%ROOT%\build-static`，`-DCMAKE_BUILD_TYPE=Release -DCMAKE_CXX_COMPILER=clang-cl -DBUILD_SHARED_LIBS=OFF`，不传 sanitizer flags。
- 临时脚本另为每套 CTest 写出 `--output-junit` XML；ASan 静态配置下用与 CTest 相同参数直接运行全部 10 个可执行文件（module loader 传三个夹具 DLL 与 `lib/tests/module_demo.cpp`，exposure/tonecurve/whitebalance 分别传各自模块 DLL，其余无参数），退出码全为 0。

## ASan 本轮生效证据

- `build-asan-static` 构建日志显示新模块 `CMakeFiles\captraw_whitebalance_module.dir\modules\whitebalance\whitebalance_module.cpp.obj` 与 F1 修改后的 `CMakeFiles\captraw_dcp_tables.dir\src\dcp_tables.cpp.obj` 的 clang-cl 编译行均含 `/DWIN32 /D_WINDOWS /EHsc /fsanitize=address -fsanitize-address-use-after-scope`；全局 flags 同样作用于其余库、tonecurve/exposure/demo 模块与测试目标。
- `dumpbin /dependents` 确认：ASan 静态构建的 **10 个 smoke `.exe`**、`captraw_exposure_module.dll`、`captraw_tonecurve_module.dll`、**`captraw_whitebalance_module.dll`**、`captraw_module_demo.dll` 全部依赖 `clang_rt.asan_dynamic-x86_64.dll`；ASan 共享构建的 `captraw_whitebalance_module_smoke.exe`、`captraw_whitebalance_module.dll` 与 `captraw_kernel.dll` 同样依赖该 DLL。
- `dumpbin /imports` 在 `captraw_whitebalance_module_smoke.exe` 中列出 `__asan_init`、`__asan_register_globals`、`__asan_unregister_globals`、`__asan_report_load1/2/4/8`、`__asan_report_store1/2/4/8/_n` 等插桩导入符号。
- 本轮在临时目录再次用相同 `clang-cl` ASan flags 编译并运行最小 use-after-free 正向探针（`%ROOT%\fuzz\asan_positive.cpp`）：输出 `ERROR: AddressSanitizer: heap-use-after-free`、`READ of size 4`、`ABORTING`，退出码 1；证明该动态 ASan 运行时在本轮环境确实能拦截内存错误。
- 三套构建/测试日志与 10 个测试的直接运行输出中均无 `AddressSanitizer`/`ERROR:`/`FAILED`/`error:` 命中，仅出现下方 1 条 `warning:`；正向探针日志中只有预期的 `heap-use-after-free` 报告。10 个测试的 ASan 输出全部为 0 failures。

## 本轮 clang-cl 编译警告（非 ASan 报告、非测试失败）

三套配置（静态无 sanitizer、静态 ASan、共享 ASan）均出现且仅出现以下 1 条警告，位于新增白平衡模块测试，未阻止构建或测试，也未产生 ASan 报告。本轮未修改该文件：

```text
C:\Users\He0xD\CodeBank\CaptRAW\lib\tests\whitebalance_module_smoke.cpp(1604,24): warning: unused variable 'full_roi' [-Wunused-variable]
```

- 对应源码第 1604 行声明了 `const captraw_rect full_roi = {0, 0, width, height};`，但在该测试块内后续未使用，触发 clang-cl `-Wunused-variable`。这是测试代码的编译警告，不是 sanitizer 诊断或测试失败；是否清理由源码维护者另行决定。
- 生产库/模块源及 `dcp_tables` F1 改动未产生警告；Round 7 的两条 `dcp_apply_smoke.cpp` 警告仍未出现。

## 本轮未验证与限制

- 仅验证本机 Windows x64 的 clang-cl/lld-link 23.1.7 + CMake 4.5.2 + Ninja 1.13.2 静态无 sanitizer、静态 ASan、共享 ASan 三套；POSIX/Linux/macOS、GCC、Apple Clang、MSVC 本轮重跑及其他编译器版本未验证（root MSVC 的 10/10 结论不由本轮 clang-cl 运行替代）。
- Windows ASan 不支持 LeakSanitizer；泄漏未覆盖。未启用 UBSan/TSan/MSan；ASan 通过不代表所有未定义行为、数值精度或逻辑正确性都被覆盖。
- 本轮没有为 F1 新守卫、`whitebalance_module` 或 `tonecurve_module` 编写新的随机/定向模糊探针，也未在 F1 后重跑此前 DCP metadata/tables/apply 的模糊探针；仅执行现有 10 个 CTest 断言。新守卫的坏曲线行为与白平衡模块数值以各自 smoke 测试断言为准，本轮未做额外的独立 ART 数值 oracle 对比。
- 本轮未传入 ART 真实 DCP 语料：默认 CTest 中 `dcp_metadata_smoke` 显示可选扫描 skipped，2,437 与 1,220 checks 均为合成用例；任务提及的带 160 DCP 扫描合计 77,138 是按既有计数推算，本轮未实测。
- 未测共享无 sanitizer、Debug/`/MDd`（clang-cl ASan 不支持调试 CRT 链接）、静态 CRT、Visual Studio 多配置生成器，亦未涉及 Electron/GUI/产品打包链路。


## Round 13 后续（unused 警告清理，2026-12-20）

Round 13 的 whitebalance smoke 有 1 条 clang-cl `unused variable full_roi` 警告；root 已删除该未用测试局部量（无行为变化），未重跑 Clang/ASan 验证；上节 ASan 10/10 76,497 checks 仍是清理前实测。
