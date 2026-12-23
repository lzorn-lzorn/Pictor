// UITemplateEngine.cpp — 模板注册/实例化实现.

#include <caelum/UITemplateEngine.hpp>

#include <caelum/UILoader.hpp>
#include <caelum/widgets/Button.hpp>
#include <caelum/widgets/TextInput.hpp>
#include <caelum/widgets/TextWidget.hpp>

#include <infra/serde/SerdeJsonEngine.hpp>

#include <fstream>
#include <sstream>

namespace caelum::ui {

// 模式 "${field.path}" → 值(未匹配空串; substitute/rebind 共用).
std::string resolveBindValue(std::string const& Pattern, infra::SerdeADT const& DataItem);

namespace {

// "${field.path}" → 值 纯字符串替换(字符串叶节点整体重建; 容器递归).
void substituteBindings(infra::SerdeADT& Node, infra::SerdeADT const& DataItem)
{
    if (Node.isString())
    {
        std::string Text = Node.asString();
        size_t Pos = 0;
        while ((Pos = Text.find("${", Pos)) != std::string::npos)
        {
            size_t const End = Text.find('}', Pos + 2);
            if (End == std::string::npos)
            {
                break;
            }
            std::string const Path = Text.substr(Pos + 2, End - Pos - 2);
            // 路径取字段(支持 "a.b" 多层; 未匹配 → 空串).
            std::string Replacement;
            infra::SerdeADT const* Field = &DataItem;
            size_t Dot = 0;
            while (Field && Field->isObject())
            {
                size_t const Next = Path.find('.', Dot);
                std::string const Key = Next == std::string::npos
                    ? Path.substr(Dot) : Path.substr(Dot, Next - Dot);
                infra::SerdeADT const* Child = nullptr;
                for (auto const& [K, V] : Field->asObject())
                {
                    if (K == Key)
                    {
                        Child = &V;
                        break;
                    }
                }
                if (!Child)
                {
                    Field = nullptr;
                    break;
                }
                if (Next == std::string::npos)
                {
                    if (Child->isString())
                    {
                        Replacement = Child->asString();
                    }
                    Field = nullptr;
                    break;
                }
                Field = Child;
                Dot = Next + 1;
            }
            Text.replace(Pos, End - Pos + 1, Replacement);
            Pos += Replacement.size();
        }
        Node = infra::SerdeADT(std::move(Text));
        return;
    }
    if (Node.isObject())
    {
        for (auto& [Key, Value] : Node.asObject())
        {
            (void)Key;
            substituteBindings(Value, DataItem);
        }
        return;
    }
    if (Node.isArray())
    {
        for (auto& Element : Node.asArray())
        {
            substituteBindings(Element, DataItem);
        }
    }
}

} // namespace

UIItemTemplateRegistry& UIItemTemplateRegistry::instance() noexcept
{
    static UIItemTemplateRegistry Registry;
    return Registry;
}

void UIItemTemplateRegistry::registerTemplate(std::string_view Id, std::string_view UiPath)
{
    Entry& Entry = Templates[std::string(Id)];
    Entry.Path = std::string(UiPath);
    Entry.Loaded = false;
}

void UIItemTemplateRegistry::registerTemplate(std::string_view Id, infra::SerdeADT Fragment)
{
    Entry& Entry = Templates[std::string(Id)];
    Entry.Fragment = std::move(Fragment);
    Entry.Loaded = true;
}

UIItemTemplateRegistry::Entry& UIItemTemplateRegistry::resolve(std::string_view Id)
{
    Entry& Entry = Templates[std::string(Id)];
    if (!Entry.Loaded && !Entry.Path.empty())
    {
        // 冷路径: 按路径加载(候选前缀; 模板文件较小, 一次解析).
        static constexpr char const* Prefixes[] = {"", "../", "../../", "../../../"};
        for (char const* Prefix : Prefixes)
        {
            std::ifstream File(std::string(Prefix) + Entry.Path, std::ios::binary);
            if (!File)
            {
                continue;
            }
            std::ostringstream Buffer;
            Buffer << File.rdbuf();
            try
            {
                infra::SerdeJsonEngine Engine;
                Entry.Fragment = Engine.parse(Buffer.str());
                Entry.Loaded = true;
                break;
            }
            catch (std::exception const&)
            {
                // 下一候选.
            }
        }
    }
    return Entry;
}

std::unique_ptr<Widget> UIItemTemplateRegistry::instantiate(std::string_view Id,
                                                            infra::SerdeADT const& DataItem)
{
    Entry& Entry = resolve(Id);
    if (!Entry.Loaded)
    {
        return nullptr;
    }
    if (Entry.Binds.empty() && !Entry.Fragment.isNull())
    {
        compileBinds(Entry.Fragment, Entry.Binds);   // 首实例化编译绑定清单
    }
    // 深拷贝 + 绑定替换.
    infra::SerdeADT Copy = Entry.Fragment;
    substituteBindings(Copy, DataItem);
    auto Loaded = UILoader::load(Copy);
    return Loaded ? std::move(Loaded->Root) : nullptr;
}

// "${...}" 出现位置 → 条目控件树 child 索引路径(仅沿 children 数组下钻;
// 与 UILoader 的挂接顺序一致).
void UIItemTemplateRegistry::compileBinds(infra::SerdeADT const& Fragment,
                                          std::vector<BindPath>& Out)
{
    if (!Fragment.isObject())
    {
        return;
    }
    // root 的 children 数组.
    infra::SerdeADT const* Children = nullptr;
    for (auto const& [Key, Value] : Fragment.asObject())
    {
        if (Key == "children")
        {
            Children = &Value;
            break;
        }
    }
    if (!Children || !Children->isArray())
    {
        return;
    }
    auto Visit = [&](auto&& Self, infra::SerdeADT const& Node,
                     std::vector<size_t>& Path) -> void {
        if (Node.isString() && Node.asString().find("${") != std::string::npos)
        {
            Out.push_back({Path, Node.asString()});
            return;
        }
        if (Node.isObject())
        {
            infra::SerdeADT const* ChildArray = nullptr;
            for (auto const& [Key, Value] : Node.asObject())
            {
                if (Key == "children")
                {
                    ChildArray = &Value;
                    break;
                }
            }
            if (ChildArray && ChildArray->isArray())
            {
                for (size_t I = 0; I < ChildArray->asArray().size(); ++I)
                {
                    Path.push_back(I);
                    Self(Self, ChildArray->asArray()[I], Path);
                    Path.pop_back();
                }
            }
        }
    };
    for (size_t I = 0; I < Children->asArray().size(); ++I)
    {
        std::vector<size_t> Path{I};
        Visit(Visit, Children->asArray()[I], Path);
    }
}

void UIItemTemplateRegistry::rebind(std::string_view Id, Widget& ItemRoot,
                                    infra::SerdeADT const& DataItem)
{
    Entry& Entry = resolve(Id);
    if (!Entry.Loaded)
    {
        return;
    }
    if (Entry.Binds.empty() && !Entry.Fragment.isNull())
    {
        compileBinds(Entry.Fragment, Entry.Binds);
    }
    for (BindPath const& Bind : Entry.Binds)
    {
        // 沿 child 索引路径找到目标控件.
        Widget* Target = &ItemRoot;
        bool Valid = true;
        for (size_t Index : Bind.ChildPath)
        {
            if (!Target || Index >= Target->getChildCount())
            {
                Valid = false;
                break;
            }
            Target = Target->getChildAt(Index);
        }
        if (!Valid || !Target)
        {
            continue;
        }
        // 解析数据字段路径并应用(TextBlock/Button/TextInput 三类文本宿主).
        std::string Value = resolveBindValue(Bind.Pattern, DataItem);
        if (auto* Text = dynamic_cast<TextWidget*>(Target))
        {
            Text->setText(std::move(Value));
        }
        else if (auto* Btn = dynamic_cast<Button*>(Target))
        {
            Btn->setText(std::move(Value));
        }
        else if (auto* Input = dynamic_cast<TextInput*>(Target))
        {
            Input->setValue(std::move(Value));
        }
    }
}

// 模式 "${field.path}" → 值(未匹配空串; 供 rebind 使用).
std::string resolveBindValue(std::string const& Pattern, infra::SerdeADT const& DataItem)
{
    size_t const Begin = Pattern.find("${");
    if (Begin == std::string::npos)
    {
        return {};
    }
    size_t const End = Pattern.find('}', Begin + 2);
    if (End == std::string::npos)
    {
        return {};
    }
    std::string const Path = Pattern.substr(Begin + 2, End - Begin - 2);
    infra::SerdeADT const* Field = &DataItem;
    size_t Dot = 0;
    while (Field && Field->isObject())
    {
        size_t const Next = Path.find('.', Dot);
        std::string const Key = Next == std::string::npos ? Path.substr(Dot)
                                                          : Path.substr(Dot, Next - Dot);
        infra::SerdeADT const* Child = nullptr;
        for (auto const& [K, V] : Field->asObject())
        {
            if (K == Key)
            {
                Child = &V;
                break;
            }
        }
        if (!Child)
        {
            return {};
        }
        if (Next == std::string::npos)
        {
            return Child->isString() ? Child->asString() : std::string{};
        }
        Field = Child;
        Dot = Next + 1;
    }
    return {};
}

std::unique_ptr<Widget> instantiateItemTemplate(std::string_view Id,
                                                infra::SerdeADT const& DataItem)
{
    return UIItemTemplateRegistry::instance().instantiate(Id, DataItem);
}

} // namespace caelum::ui
