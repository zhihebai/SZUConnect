// Windows 11 的设置行。一组是一张卡：图标、标题、说明在左，控件在右，行间一条细线。
// 行高 48，带说明 60；文字放大或窗口很窄时控件换到下一行。页面只描述内容，尺寸都在这里。
#pragma once
#include <functional>
#include <string>
#include <vector>

#include "scene.hpp"

namespace szu::app {

struct CardRow {
    std::string id;                    // 标题的编号，也是这一行滑动时的锚点
    std::string glyph;                 // szu_icons.inc 里的名字，不带 f. 前缀；空着就不画图标
    std::wstring title, detail;
    std::string detail_id;
    std::string detail_color = "textSecondary";
    Role title_role = Role::heading;
    Role detail_role = Role::text;
    bool indent = false;               // 没有图标的从属行，文字仍和上一行对齐
    bool enabled = true;
    std::function<void(Builder&)> lead;   // 代替图标的 20 DIP 控件，例如勾选框
    std::wstring value;                   // 右侧的次要文字，例如网址的域名；放不下就挪到标题下面
    std::wstring spoken;                  // 读屏念的整句，空着就念标题
    float height = 0;                     // 行高下限，0 表示 48 或 60
};

class SettingsCard {
public:
    using Content = std::function<void(Builder&)>;
    /// title 为空就不画小标题。side 画在小标题同一行的右端。
    SettingsCard(Builder& b, std::string id, std::wstring title = {}, float side_width = 0, const Content& side = {});
    ~SettingsCard() { finish(); }
    SettingsCard(const SettingsCard&) = delete;
    SettingsCard& operator=(const SettingsCard&) = delete;

    /// width 是右侧控件的总宽，height 是控件高。content 在右侧竖直居中的区域里画。
    void row(const CardRow& spec, float width = 0, float height = 0, const Content& content = {});
    /// 开关行：右侧“开 / 关”加开关。
    void toggle(const CardRow& spec, std::string id, std::wstring name, bool on, std::function<void()> action, bool enabled = true);
    /// 整行可点。end 是行尾图标：right 进入下一页，down 原地展开，out 打开网页。
    void button(const CardRow& spec, std::string id, std::wstring name, std::function<void()> action,
                std::string end = "right", bool enabled = true, bool expanded = false);
    /// 行内自由内容，例如账号输入框、展开后的说明。left 是左边缩进。
    void body(const std::string& anchor, float left, float top, float bottom, const Content& content, bool separate = false);
    void finish();
    float inner_left() const { return b_.left() + 16; }

private:
    void line(const std::string& anchor);
    std::size_t begin_row(const std::string& anchor);
    void end_row(std::size_t first, const std::string& anchor);
    Builder& b_;
    std::string id_;
    std::size_t panel_ = 0;
    float top_ = 0;
    int rows_ = 0;
    std::vector<std::size_t> buttons_;
    bool done_ = false;
};

/// 小标题上方、卡片与卡片之间的间距。
void card_gap(Builder& b);
float card_button_width(Builder& b, const std::wstring& label, bool tail = false);
float card_combo_width(Builder& b, const std::wstring& label);
/// 快捷键键帽。keys 形如 Ctrl+Shift+R，多组用 / 隔开。
float card_keys_width(Builder& b, const std::wstring& keys);
void card_keys(Builder& b, const std::wstring& keys);
/// 右侧成排的按钮，靠右对齐，间距 8。
void card_buttons(Builder& b, std::vector<ButtonSpec> items);
/// 输入框左边的短标签加输入框，一行一个。
void card_field(Builder& b, const std::wstring& label, float label_width, const std::function<void(Builder&)>& field);

}  // namespace szu::app
