# 设计与共享资源

设计参数在 `shared/design-tokens.json`，文案在 `shared/copy.zh-CN.json`，图标在 `shared/icons/`。修改这些源文件后，用生成器更新 Swift 与 C++ 资源。

颜色按浅色／深色主题及用途组织。状态同时使用文字、图标和颜色表达。macOS 菜单栏浮窗和系统窗口各自适配字号与可用空间。

控件提供可读名称、键盘焦点和清晰状态，遵循减少动态效果及 Windows 高对比度设置。在对应系统上检查界面、键盘操作和读屏效果。

```sh
python3 tools/generate_shared.py --check
python3 tools/check_ui_resources.py
python3 tools/check_contrast.py
```
