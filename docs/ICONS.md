# 图标资源

macOS 应用图标使用浅色底、向上延伸的黑线和绿点。修改时编辑 `shared/icon/` 中的 SVG 母版，再运行 `python3 tools/make_icons.py --macos-only`。生成器保留母版原件。

| 母版 | 用途 |
| --- | --- |
| `app-icon.svg` | 64 像素及以上的应用图标，以及应用内显示的 64、128、192 像素图标 |
| `app-icon-small.svg` | 16、32 像素图标，加粗线条并放大绿点 |

`MacIconV2.appiconset` 提供 10 个 macOS 图标槽位，`AppIcon.appiconset` 用于 iOS，`AppIconDisplay.imageset` 提供 3 个应用内显示槽位。生成器还会更新 `shared/icon/app-icon-1024.png` 和 `shared/icon/SZUConnect.icns`。安装盘按应用的 `CFBundleIconFile` 读取图标。更换图标设计时，为 macOS 图标集换一个名称，并同步更新工程和图标生成脚本。

| 命令 | 作用 |
| --- | --- |
| `python3 tools/make_icons.py --macos-only` | 只更新 macOS 应用图标和应用内显示图 |
| `python3 tools/make_icons.py --windows-only` | 只更新 Windows 应用和托盘 ICO |
| `python3 tools/make_icons.py` | 更新全部平台图标，包括 iOS 和 Windows 托盘 |
| `python3 tools/icon_source.py` | 生成 `shared/icons/` 中的线性 SVG |
| `python3 tools/generate_shared.py` | 从线性 SVG 生成平台图标路径表 |

macOS 菜单栏图标由 `StatusMark` 实时绘制，与浮窗共用连接状态和线条形状。iOS 满幅图标、Windows 应用图标和托盘状态图由生成脚本绘制。Windows ICO 使用无损 PNG 编码，原生测试检查尺寸、透明度和系统加载接口。

普通构建直接使用仓库内的资源。重新生成位图需要 Pillow、Node.js 和 `sharp` 模块，可通过 `SZU_SHARP` 指定模块路径。修改后检查小尺寸、深浅外观、程序坞和应用内显示效果。
