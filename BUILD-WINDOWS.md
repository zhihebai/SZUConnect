# 构建 Windows 版

Windows 版使用 C++20 与 Win32，界面基于 Direct2D／DirectWrite，并提供 UI Automation 辅助功能支持。

MSVC 运行库与固定版本的 libcurl、yaml-cpp 静态链接，证书由系统 Schannel 验证。首次构建需联网获取依赖源码，发行包无需额外 DLL。

编译器支持时，MSVC Release 构建启用跨文件优化。

## 环境

- Windows 11 x64。
- Visual Studio 2022 的“使用 C++ 的桌面开发”，包含 MSVC v143、Windows SDK 和 CMake 3.21+。
- Python 3，用于共享资源、测试数据和 ZIP 完整性检查。脚本使用 `-B -X utf8`，CI 使用 Python 3.12。
- 安装 Node.js 后，CMake 还会注册校园直连脚本测试。缺少 Node.js 时该项不会出现在 CTest 清单中。

## 一次构建与打包

在 Developer PowerShell for VS 2022 中进入仓库根目录，运行打包脚本。

```powershell
.\windows\SZUConnect\scripts\package-windows.ps1
```

默认构建目录位于系统临时目录，按源目录区分。报告与包分别位于其中的 `reports` 和 `dist`。构建、报告和输出目录均须在仓库外。再次打包时指定新的输出目录，保留已有产物。

```powershell
$build = Join-Path $env:TEMP 'SZUConnect-build'
$reports = Join-Path $env:TEMP 'SZUConnect-reports'
$dist = Join-Path $env:TEMP 'SZUConnect-dist'
.\windows\SZUConnect\scripts\package-windows.ps1 -BuildDir $build -ReportDir $reports -OutputDir $dist
```

下面两条命令分别构建和检查 Debug 版。

```powershell
.\windows\SZUConnect\scripts\build-windows.ps1 -Configuration Debug -BuildDir $build
.\windows\SZUConnect\scripts\test-windows.ps1 -Configuration Debug -BuildDir $build -ReportDir $reports -SkipBuild
```

`test-windows.ps1` 默认先构建。加 `-SkipBuild` 后仍运行 CTest、共享资源检查和原生离线自检。打包只使用 Release。只有源码、资源和内嵌文档与已有构建一致时才使用 `-SkipBuild`。

缺少必需依赖、检查失败或回执无效时，脚本返回非零退出码。报告分别记录通过、失败和跳过的检查。

直接使用 CMake 时也要指定仓库外目录。

```powershell
cmake -S windows/SZUConnect -B $build -G 'Visual Studio 17 2022' -A x64 -DBUILD_TESTING=ON
cmake --build $build --config Release
ctest --test-dir $build -C Release --no-tests=error --output-on-failure
```

在其他系统上可单独编译和测试业务核心。

```sh
cmake -S windows/SZUConnect -B /tmp/SZUConnect-core -DCMAKE_BUILD_TYPE=Release
cmake --build /tmp/SZUConnect-core
ctest --test-dir /tmp/SZUConnect-core --no-tests=error --output-on-failure
```

原生构建、UI Automation、凭据管理器、无线接口和校园认证需在 Windows 上验证。

## 原生离线自检

单独检查已有构建时运行以下命令。脚本在新的 `smoke-<随机标识>` 目录中生成 `receipt.json` 和位图。

```powershell
.\windows\SZUConnect\scripts\self-check-windows.ps1 -Configuration Release -BuildDir $build -ReportDir $reports
```

自检以 `--offline-smoke --smoke-output <绝对 JSON 路径>` 启动独立实例，仅使用假数据和模拟服务。回执采用 `schemaVersion 3`。进程须正常退出，版本和构建号匹配，检查前后的 EXE 哈希一致。

| 检查 | 通过条件 |
| --- | --- |
| 服务隔离 | 恰好一次模拟认证。正式服务创建、正式存储与凭据访问、联网、Wi-Fi 调用、启动监听和开机启动写入均为零 |
| 原生窗口 | 在实际 HWND 中绘制主面板、历史记录、设置、帮助、关于。后三项使用独立窗口。检查搜索、密码遮盖、草稿和逐层返回 |
| 按下与取消 | 在设置窗口执行 200 轮关闭按钮按下，轮换系统取消、Esc、丢失鼠标捕获和移出后松开。页面不重建，原生 EDIT 的焦点、内容和选区不变 |
| 隐藏与唤回 | 检查 6 次窗口呈现。隐藏或最小化期间处理 40 条变更消息，不重建页面。唤回时显示最新状态，隐藏时拒绝旧 UI Automation 操作 |
| 离屏绘制 | Direct2D 和 WIC 生成 24 张 `receipt.json.ui-<场景>.bmp`。核对顺序、尺寸、主题、缩放和像素，位图合计不超过 48 MiB |

离屏样本包括 300 DIP 主面板、560／680 DIP 分栏、短窗、三个设置页、搜索、许可和校园直连设置。主面板检查 96／120／144／168／192 DPI，另用 150% 和 200% 文字检查选定页面。CI 在校验后将 BMP 转为 PNG 供查看。

如需逐帧对比，先完成 Release 构建，再为离屏图指定一个不存在的目录。

```powershell
$frames = Join-Path $reports ("views-" + [guid]::NewGuid().ToString('N'))
& (Join-Path $build 'Release\szu_compact_view_native_tests.exe') --screenshots $frames
```

图像由测试程序绘制，不截取桌面。四组记录分别检查托盘四个方向的开合与中途反向。

- `tray-evidence.csv` 记录圆心位置、像素和开合进度。
- `tray-markers-online.csv` 记录在线时线条两端与圆点的位置。
- `tray-markers.csv` 记录断线、提示点和暂停标记的各段轨迹。
- `tray-endpoints.csv` 对比托盘图标、动画首帧及空心和实心的交接。可对照 `tray-endpoints.png` 查看。

这些结果可复查绘制与命中范围。图标溢出、多屏切换及实际任务栏遮挡仍需在桌面检查。

自检模拟通知区域的鼠标和键盘回调。真实托盘、系统通知、跨屏缩放、输入法、讲述人和联网恢复按[实机测试](WINDOWS-TESTING.md)另行验证。

内部默认 10 秒截止，脚本外层 15 秒。超时或失败保留 stdout、stderr 及已有回执。CTest 的 JUnit 位于报告目录中的 `ctest-<Configuration>-<随机标识>/core-tests.xml`。

校园直连设置的配置变换和文件事务测试使用假配置与临时目录，覆盖规则顺序、DNS 模式、解析限制、加密备份、并发修改及撤销。自动测试不读取实际订阅，不改正在运行的代理配置，也不代替客户端重新加载后的实测。

## 发行包

发行文件名采用 `SZUConnect-<版本>-win-x64.exe`。构建号保留在内部元数据、诊断文件和回执中。脚本核对 CMake、应用常量、资源文件、应用清单、EXE 版本及 x64 PE 标识。

GitHub 正式版同时提供 Windows EXE 和对应的 `SZUConnect-<版本>-win-x64.exe.sig`。签名必须对应最终发布的 EXE 字节。替换 EXE 后要重新生成签名并核对长度和 SHA-256。签名私钥不进入源码、安装包、公开附件或测试回执。

签名输入为 ASCII 文本 `SZUConnect-Windows-x64-v1\n<版本>\n<字节数>\n<小写 SHA-256>\n`，版本不含 v，长度取十进制，换行用 LF。使用 ECDSA P-256 和 SHA-256。将 64 字节的 IEEE P1363 签名编码为 128 个十六进制字符，不加换行。

内部 ZIP 仅包含 `SZUConnect-<版本>-win-x64/SZUConnect.exe`，须与独立 EXE 字节一致。包清单采用 `schemaVersion 2`，与原生离线回执分别校验。打包还比对 EXE、内嵌文档和回执的哈希。清单、回执及校验文件保存在 ZIP 外。

程序内嵌[使用说明](docs/PACKAGE-WINDOWS.md)、项目 MIT 许可、第三方声明及 curl 许可。第三方声明包含 AutoSZUWeb 和 yaml-cpp 的完整 MIT 文本。在“设置 → 通用 → 关于深大随连”中点“许可”可离线查看和复制，便携模式同样可用。

安装器仍将上述四份文档部署到 `%LOCALAPPDATA%\Programs\SZUConnect\current\开源许可`，沿用清单校验、升级备份和回滚流程。构建与测试文档保留在仓库中。

打包使用独立临时目录，检查完整性后输出。保留已有包，失败只清理当前操作创建的临时或未完成产物。EXE 没有 Windows Authenticode 代码签名。应用内更新使用项目公钥验证独立签名，首次运行仍可能出现系统安全提示。

## 运行

- 普通启动时安装或更新 `%LOCALAPPDATA%\Programs\SZUConnect`，创建开始菜单入口，并迁移已启用的登录时启动与已识别的旧快捷方式。升级前先保存修改，等登录或导出完成后从托盘退出旧版。旧实例不支持安全退出协商或拒绝退出时，安装会停止并提示重试。替换失败时先核对原版本的备份。备份有缺失或内容不符时，保留现有文件并停止回滚。未知文件和旧下载保留。
- 验证原有清单和哈希后，将“说明与许可”目录更新为“开源许可”。旧程序和目录保留在升级备份中。
- `--portable` 仅跳过自动部署，仍可能访问正式账号、设置和网络。需要隔离时使用离线自检。
- `--background` 启动后仅显示通知区域图标。
- `--observe-only` 可进行真实联网检测，不提交账号密码，不部署程序或改写正式数据、快捷方式和启动项。只读和离线自检均不检查新版本。
- 左击托盘图标打开主面板，拖离后成为独立窗口。关闭窗口仍在托盘运行。按 `Esc` 逐层返回，按 `Ctrl+Q` 或从托盘菜单退出。其他操作见[键盘与辅助功能](docs/WINDOWS-UI-PARITY.md#键盘与辅助功能)。
- 设置和记录保存在 `%LOCALAPPDATA%\SZUConnect`，账号保存在 Windows 凭据管理器，可在“设置 → 通用”中删除。
- “设置 → 通用”提供通知和检查更新两个独立开关。默认自动检查 GitHub 正式版。用户查看更新说明并点“下载并安装”后，应用通过 HTTPS 下载 Windows x64 EXE 和独立签名，核对固定项目来源、长度、SHA-256 和项目签名，通过后才启动安装。用户也可前往 GitHub 手动下载。
- 开机启动仅在用户启用设置后注册。

自动找网只连接已记住且选定的 Wi-Fi。开放网络可用临时连接，加密网络使用 Windows 已保存的配置。应用不读取无线密码或改写无线配置。允许打开 Wi-Fi 的选项单独设置。网络核验、权限及设备检查见[实机测试](WINDOWS-TESTING.md)。

## 卸载

普通安装在当前用户的卸载注册项中登记应用。系统“设置 → 应用 → 已安装的应用 → 深大随连 → 卸载”和应用内“设置 → 通用 → 卸载深大随连”打开同一原生确认窗口。

卸载命令在创建正式运行时前处理。确认后正常退出应用，清理受管程序、所属快捷方式和开机启动项。默认保留账号及本机数据。勾选“同时删除已保存账号、设置、网络记忆和记录”后才清理凭据与数据目录。

删除前核对固定目录、清单及文件类型。遇到未知文件、链接、文件占用或权限错误时保留未完成部分，报告原因，允许重试。不扫描下载包、导出报告、源码或用户备份。

卸载前先确认退出后清理程序能够运行。清理程序等待本轮卸载实例退出，再核对并删除其临时 EXE 和空目录。不创建计划任务，不调整脚本执行策略。

自动卸载回归使用隔离目录、假账号和模拟数据，不接触正式凭据。临时清理程序就绪后，继续检查正式卸载所用的映像和目录校验。实机回归使用已备份的安装并保留本机数据，删除账号由用户确认。

## Windows 本机验收

保留打包结果及离线回执，按[验收矩阵](WINDOWS-TESTING.md#验收矩阵)检查 Windows 11 实际桌面。CI 在 Windows Server 2022 上构建和测试，设备、权限及校园网络需单独验收。

只读与离线模式使用独立实例标识。实机检查先使用只读模式，再正常退出并按需使用普通模式。真实登录和自动恢复由账号持有人在相应校园网络中验证。
