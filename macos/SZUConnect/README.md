# macOS 应用源码

[SZUConnectApp.swift](Sources/SZUConnectApp.swift) 是程序入口。[PanelController.swift](Sources/PanelController.swift) 管理 macOS 菜单栏和窗口，[PanelSession.swift](Sources/PanelSession.swift) 连接 SwiftUI 界面和 [AppModel.swift](Sources/AppModel.swift)。SRun 编码使用 C++。

Xcode 工程由 `Scripts/generate_project.py` 生成，离线测试位于 [Tests/](Tests/)。检测、登录和自动恢复的调用关系见[连接流程](../../docs/CONNECTION-FLOW.md)。

应用标识、系统凭据标识和已有数据格式须保持兼容。iOS 目标仅供代码复用与编译探索，尚未发行。

[构建说明](../../BUILD-MAC.md) · [平台约定](AGENTS.md) · [项目首页](../../README.md)
