#include "renderer/ui/ui.hpp"

#include "core/diagnostics/log.hpp"
#include "core/globals.hpp"
#include "core/module_info.hpp"
#include "core/scheduler/scheduler.hpp"
#include "renderer/anti_afk.hpp"
#include "renderer/graphics.hpp"

#include <Windows.h>

#include <commdlg.h>
#include <imgui/addons/imgui_notify.h>
#include <imgui/imgui.h>
#include <imgui/imgui_internal.h>

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cstdio>
#include <filesystem>
#include <fstream>
#include <functional>
#include <mutex>
#include <sstream>
#include <thread>

std::deque<module::core::graphics::ui::ui_instruction_t> module::core::graphics::ui::ui_queue;

static std::unordered_map<std::string, bool> checkbox_states;
static std::unordered_map<std::string, float> slider_states;
static std::unordered_map<std::string, int> combo_states;
static std::unordered_map<std::string, int> listbox_states;

std::vector<module::core::graphics::ui::editor_tab_t> module::core::graphics::ui::c_ui::editor_tabs;
int module::core::graphics::ui::c_ui::active_tab = 0;
int module::core::graphics::ui::c_ui::tab_counter = 0;
int module::core::graphics::ui::c_ui::current_script = 0;

static const char* script_labels[] = {"infinite_yield.lua", "unc_check.lua", "vuln_test.lua", "unnamed_esp.lua",
                                      "myriad.lua",         "sunc.lua",      "cobalt.lua",    "dex.lua",
                                      "executor_tester.lua"};

static const char* script_sources[] = {
    ("loadstring(game:HttpGet(\"https://raw.githubusercontent.com/EdgeIY/infiniteyield/master/source\"))()"),
    ("loadstring(game:HttpGet(\"https://raw.githubusercontent.com/unified-naming-convention/NamingStandard/refs/heads/"
     "main/UNCCheckEnv.lua\"))()"),
    ("loadstring(game:HttpGet(\"https://raw.githubusercontent.com/zryr/Vulnerability-Check/refs/heads/main/"
     "Script\"))()"),
    ("pcall(function() "
     "loadstring(game:HttpGet('https://raw.githubusercontent.com/ic3w0lf22/Unnamed-ESP/master/UnnamedESP.lua'))() "
     "end)"),
    ("loadstring(game:HttpGetAsync(\"https://github.com/Proton-Utilities/Myriad/releases/latest/download/"
     "myriad.luau\"))()"),
    ("getgenv().sUNCDebug = {[\"printcheckpoints\"] = false, [\"delaybetweentests\"] = 0, [\"printtesttimetaken\"] = "
     "false} loadstring(game:HttpGet(\"https://script.sunc.su/\"))()"),
    ("loadstring(game:HttpGet(\"https://github.com/notpoiu/cobalt/releases/latest/download/Cobalt.luau\"))()"),
    ("loadstring(game:HttpGet(\"https://raw.githubusercontent.com/infyiff/backup/main/dex.lua\"))()"),
    ("loadstring(game:HttpGet(\"https://raw.githubusercontent.com/GmilerlolYT/ExecutorTester/refs/heads/main/Hi\"))()")};

namespace
{
constexpr size_t kMaxQueuedCallbacks = 512;
constexpr size_t kMaxQueuedToasts = 32;

std::mutex& callback_mutex()
{
    static std::mutex mutex;
    return mutex;
}

std::deque<std::function<void(lua_State*)>>& callback_queue()
{
    static std::deque<std::function<void(lua_State*)>> queue;
    return queue;
}

struct pending_toast_t
{
    std::string title;
    std::string content;
};

std::mutex& toast_mutex()
{
    static std::mutex mutex;
    return mutex;
}

std::deque<pending_toast_t>& toast_queue()
{
    static std::deque<pending_toast_t> queue;
    return queue;
}
} // namespace

void module::core::graphics::ui::c_ui::queue_callback(std::function<void(lua_State*)> callback)
{
    if (!callback)
        return;
    std::lock_guard<std::mutex> lock(callback_mutex());
    // Drop the oldest when the game thread is not draining, so a stalled
    // scheduler cannot grow this without bound.
    if (callback_queue().size() >= kMaxQueuedCallbacks)
        callback_queue().pop_front();
    callback_queue().push_back(std::move(callback));
}

void module::core::graphics::ui::c_ui::run_pending_callbacks(lua_State* L)
{
    std::deque<std::function<void(lua_State*)>> batch;
    {
        std::lock_guard<std::mutex> lock(callback_mutex());
        batch.swap(callback_queue());
    }

    if (!L)
        return;

    for (auto& callback : batch)
        callback(L);
}

void module::core::graphics::ui::c_ui::queue_toast(const std::string& title, const std::string& content)
{
    std::lock_guard<std::mutex> lock(toast_mutex());
    if (toast_queue().size() >= kMaxQueuedToasts)
        toast_queue().pop_front();
    toast_queue().push_back({title, content});
}

void module::core::graphics::ui::c_ui::flush_toasts()
{
    std::deque<pending_toast_t> batch;
    {
        std::lock_guard<std::mutex> lock(toast_mutex());
        batch.swap(toast_queue());
    }

    for (auto& toast : batch)
    {
        ImGuiToast entry(ImGuiToastType_Info, 5000);
        entry.set_title("%s", toast.title.c_str());
        entry.set_content("%s", toast.content.c_str());
        ImGui::InsertNotification(entry);
    }
}

void module::core::graphics::ui::c_ui::fire_callback_void(int ref)
{
    if (ref == LUA_NOREF || ref == LUA_REFNIL)
        return;
    queue_callback(
        [ref](lua_State* L)
        {
            lua_rawgeti(L, LUA_REGISTRYINDEX, ref);
            if (!lua_isfunction(L, -1))
            {
                lua_pop(L, 1);
                return;
            }
            lua_pcall(L, 0, 0, 0);
        });
}

void module::core::graphics::ui::c_ui::fire_callback_bool(int ref, bool val)
{
    if (ref == LUA_NOREF || ref == LUA_REFNIL)
        return;
    queue_callback(
        [ref, val](lua_State* L)
        {
            lua_rawgeti(L, LUA_REGISTRYINDEX, ref);
            if (!lua_isfunction(L, -1))
            {
                lua_pop(L, 1);
                return;
            }
            lua_pushboolean(L, val);
            lua_pcall(L, 1, 0, 0);
        });
}

void module::core::graphics::ui::c_ui::fire_callback_float(int ref, float val)
{
    if (ref == LUA_NOREF || ref == LUA_REFNIL)
        return;
    queue_callback(
        [ref, val](lua_State* L)
        {
            lua_rawgeti(L, LUA_REGISTRYINDEX, ref);
            if (!lua_isfunction(L, -1))
            {
                lua_pop(L, 1);
                return;
            }
            lua_pushnumber(L, val);
            lua_pcall(L, 1, 0, 0);
        });
}

void module::core::graphics::ui::c_ui::fire_callback_str(int ref, const std::string& val)
{
    if (ref == LUA_NOREF || ref == LUA_REFNIL)
        return;
    queue_callback(
        [ref, val](lua_State* L)
        {
            lua_rawgeti(L, LUA_REGISTRYINDEX, ref);
            if (!lua_isfunction(L, -1))
            {
                lua_pop(L, 1);
                return;
            }
            lua_pushstring(L, val.c_str());
            lua_pcall(L, 1, 0, 0);
        });
}

void module::core::graphics::ui::c_ui::fire_callback_int(int ref, int val)
{
    if (ref == LUA_NOREF || ref == LUA_REFNIL)
        return;
    queue_callback(
        [ref, val](lua_State* L)
        {
            lua_rawgeti(L, LUA_REGISTRYINDEX, ref);
            if (!lua_isfunction(L, -1))
            {
                lua_pop(L, 1);
                return;
            }
            lua_pushinteger(L, val);
            lua_pcall(L, 1, 0, 0);
        });
}

void module::core::graphics::ui::c_ui::fire_callback_color(int ref, float r, float g, float b, float a)
{
    if (ref == LUA_NOREF || ref == LUA_REFNIL)
        return;
    queue_callback(
        [ref, r, g, b, a](lua_State* L)
        {
            lua_rawgeti(L, LUA_REGISTRYINDEX, ref);
            if (!lua_isfunction(L, -1))
            {
                lua_pop(L, 1);
                return;
            }
            lua_pushnumber(L, r);
            lua_pushnumber(L, g);
            lua_pushnumber(L, b);
            lua_pushnumber(L, a);
            lua_pcall(L, 4, 0, 0);
        });
}

namespace
{
void apply_oled_lua_palette(TextEditor& editor)
{
    editor.SetLanguageDefinition(TextEditor::Lua());
    editor.SetShowWhitespaces(false);
    editor.SetTabSize(4);

    TextEditor::Palette pal = TextEditor::GetDarkPalette();
    pal[static_cast<int>(TextEditor::PaletteIndex::Default)] = IM_COL32(242, 244, 248, 255);     // #f2f4f8
    pal[static_cast<int>(TextEditor::PaletteIndex::Keyword)] = IM_COL32(255, 123, 114, 255);     // #ff7b72
    pal[static_cast<int>(TextEditor::PaletteIndex::Number)] = IM_COL32(227, 179, 65, 255);       // #e3b341
    pal[static_cast<int>(TextEditor::PaletteIndex::String)] = IM_COL32(121, 192, 255, 255);      // #79c0ff
    pal[static_cast<int>(TextEditor::PaletteIndex::CharLiteral)] = IM_COL32(121, 192, 255, 255); // #79c0ff
    pal[static_cast<int>(TextEditor::PaletteIndex::Punctuation)] = IM_COL32(139, 148, 158, 255); // #8b949e
    pal[static_cast<int>(TextEditor::PaletteIndex::Preprocessor)] = IM_COL32(210, 168, 255, 255);
    pal[static_cast<int>(TextEditor::PaletteIndex::Identifier)] = IM_COL32(242, 244, 248, 255);
    pal[static_cast<int>(TextEditor::PaletteIndex::KnownIdentifier)] = IM_COL32(210, 168, 255, 255); // #d2a8ff
    pal[static_cast<int>(TextEditor::PaletteIndex::PreprocIdentifier)] = IM_COL32(210, 168, 255, 255);
    pal[static_cast<int>(TextEditor::PaletteIndex::Comment)] = IM_COL32(90, 96, 107, 255);          // #5a606b
    pal[static_cast<int>(TextEditor::PaletteIndex::MultiLineComment)] = IM_COL32(90, 96, 107, 255); // #5a606b
    pal[static_cast<int>(TextEditor::PaletteIndex::Background)] = IM_COL32(0, 0, 0, 255);           // #000000
    pal[static_cast<int>(TextEditor::PaletteIndex::Cursor)] = IM_COL32(242, 244, 248, 255);
    pal[static_cast<int>(TextEditor::PaletteIndex::Selection)] = IM_COL32(88, 166, 255, 64);
    pal[static_cast<int>(TextEditor::PaletteIndex::ErrorMarker)] = IM_COL32(248, 81, 73, 180);
    pal[static_cast<int>(TextEditor::PaletteIndex::Breakpoint)] = IM_COL32(248, 81, 73, 128);
    pal[static_cast<int>(TextEditor::PaletteIndex::LineNumber)] = IM_COL32(90, 96, 107, 255); // #5a606b
    pal[static_cast<int>(TextEditor::PaletteIndex::CurrentLineFill)] = IM_COL32(17, 18, 20, 255);
    pal[static_cast<int>(TextEditor::PaletteIndex::CurrentLineFillInactive)] = IM_COL32(10, 10, 12, 255);
    pal[static_cast<int>(TextEditor::PaletteIndex::CurrentLineEdge)] = IM_COL32(30, 30, 34, 255);
    editor.SetPalette(pal);
}
} // namespace

void module::core::graphics::ui::c_ui::add_tab(const std::string& name, const std::string& content)
{
    tab_counter++;
    std::string tab_name = name.empty() ? ("Untitled " + std::to_string(tab_counter)) : name;
    editor_tabs.emplace_back(tab_name);
    apply_oled_lua_palette(editor_tabs.back().editor);
    if (!content.empty())
        editor_tabs.back().editor.SetText(content);
    active_tab = static_cast<int>(editor_tabs.size()) - 1;
}

void module::core::graphics::ui::c_ui::close_tab(int index)
{
    if (index < 0 || index >= (int)editor_tabs.size())
        return;
    if (editor_tabs.size() <= 1)
        return;
    editor_tabs.erase(editor_tabs.begin() + index);
    if (active_tab >= (int)editor_tabs.size())
        active_tab = (int)editor_tabs.size() - 1;
}

void module::core::graphics::ui::c_ui::initialize()
{
    add_tab("Untitled tab", "print(\"Orion ready\")");
}

static void execute_script(const std::string& src)
{
    if (src.empty())
        return;
    task_scheduler::RequestExecution(src);
}

static void render_instruction(module::core::graphics::ui::ui_instruction_t* inst, const std::string& window_name)
{
    using namespace ImGui;
    switch (inst->type)
    {
    case module::core::graphics::ui::ui_instruction_t::TEXT:
    {
        if (!inst->text_title.empty() && !inst->text_content.empty())
            Text((("%s %s")), inst->text_title.c_str(), inst->text_content.c_str());
        else if (!inst->text_content.empty())
            Text((("%s")), inst->text_content.c_str());
        else
            Text((("%s")), inst->text_title.c_str());
        break;
    }
    case module::core::graphics::ui::ui_instruction_t::BUTTON:
    {
        if (Button(inst->button_title.c_str()))
            module::core::graphics::ui::c_ui::fire_callback_void(inst->button_callback);
        break;
    }
    case module::core::graphics::ui::ui_instruction_t::CHECKBOX:
    {
        std::string id = window_name + ("/") + inst->checkbox_title;
        bool& s = checkbox_states[id];
        if (Checkbox(inst->checkbox_title.c_str(), &s))
            module::core::graphics::ui::c_ui::fire_callback_bool(inst->checkbox_callback, s);
        break;
    }
    case module::core::graphics::ui::ui_instruction_t::INPUT:
    {
        if (!inst->input_title.empty())
            Text((("%s")), inst->input_title.c_str());
        char buf[512];
        strncpy_s(buf, inst->input_text.c_str(), sizeof(buf) - 1);
        std::string label = (("##input") + std::to_string(reinterpret_cast<uintptr_t>(inst)));
        if (InputText(label.c_str(), buf, sizeof(buf), ImGuiInputTextFlags_EnterReturnsTrue))
        {
            inst->input_text = buf;
            module::core::graphics::ui::c_ui::fire_callback_str(inst->input_callback, inst->input_text);
        }
        break;
    }
    case module::core::graphics::ui::ui_instruction_t::SLIDER:
    {
        std::string id = window_name + ("/") + inst->slider_title;
        float& v = slider_states[id];
        if (SliderFloat(inst->slider_title.c_str(), &v, inst->slider_min, inst->slider_max))
            module::core::graphics::ui::c_ui::fire_callback_float(inst->slider_callback, v);
        break;
    }
    case module::core::graphics::ui::ui_instruction_t::LISTBOX:
    {
        std::string id = window_name + ("/") + inst->listbox_title;
        if (!listbox_states.count(id))
            listbox_states[id] = inst->current_item - 1;
        int& sel = listbox_states[id];
        if (BeginListBox(inst->listbox_title.c_str(), ImVec2(200, 100)))
        {
            for (int i = 0; i < (int)inst->items.size(); i++)
            {
                if (Selectable(inst->items[i].c_str(), sel == i))
                {
                    sel = i;
                    module::core::graphics::ui::c_ui::fire_callback_int(inst->listbox_callback, sel + 1);
                }
                if (sel == i)
                    SetItemDefaultFocus();
            }
            EndListBox();
        }
        break;
    }
    case module::core::graphics::ui::ui_instruction_t::COMBO:
    {
        std::string id = window_name + ("/") + inst->combo_title;
        if (!combo_states.count(id))
            combo_states[id] = inst->current_item - 1;
        int& sel = combo_states[id];
        std::vector<const char*> items_c;
        for (auto& item : inst->items)
            items_c.push_back(item.c_str());
        if (!items_c.empty())
        {
            if (Combo(inst->combo_title.c_str(), &sel, items_c.data(), (int)items_c.size()))
                module::core::graphics::ui::c_ui::fire_callback_int(inst->combo_callback, sel + 1);
        }
        break;
    }
    case module::core::graphics::ui::ui_instruction_t::COLOR_PICKER:
    {
        if (ColorEdit4(inst->text_title.c_str(), inst->color))
            module::core::graphics::ui::c_ui::fire_callback_color(inst->color_callback, inst->color[0], inst->color[1],
                                                                  inst->color[2], inst->color[3]);
        break;
    }
    case module::core::graphics::ui::ui_instruction_t::PROGRESS_BAR:
    {
        std::string overlay = std::to_string((int)(inst->progress_value * 100)) + ("%");
        ProgressBar(inst->progress_value, ImVec2(-1, 0), overlay.c_str());
        break;
    }
    case module::core::graphics::ui::ui_instruction_t::SEPARATOR:
    {
        Separator();
        break;
    }
    case module::core::graphics::ui::ui_instruction_t::SAME_LINE:
    {
        SameLine();
        break;
    }
    case module::core::graphics::ui::ui_instruction_t::SPACING:
    {
        Spacing();
        break;
    }
    case module::core::graphics::ui::ui_instruction_t::TREE_NODE:
    {
        if (TreeNode(inst->treename_title.c_str()))
        {
            module::core::graphics::ui::c_ui::fire_callback_void(inst->treenode_callback);
            TreePop();
        }
        break;
    }
    case module::core::graphics::ui::ui_instruction_t::TOOLTIP:
    {
        if (IsItemHovered())
        {
            BeginTooltip();
            Text(("%s"), inst->tooltip_text.c_str());
            EndTooltip();
        }
        break;
    }
    case module::core::graphics::ui::ui_instruction_t::COLUMNS:
    {
        Columns(inst->columns_count);
        break;
    }
    case module::core::graphics::ui::ui_instruction_t::NEXT_COLUMN:
    {
        NextColumn();
        break;
    }
    default:
        break;
    }
}

void module::core::graphics::ui::c_ui::draw_lua_ui()
{
    using namespace ImGui;
    std::unordered_map<std::string, std::vector<module::core::graphics::ui::ui_instruction_t*>> window_map;
    for (auto& inst : ui_queue)
        window_map[inst.ui_title].push_back(&inst);
    for (auto& [window_name, instructions] : window_map)
    {
        if (!Begin(window_name.c_str()))
        {
            End();
            continue;
        }
        bool has_tabbar = false;
        std::string tabbar_name;
        for (auto* inst : instructions)
        {
            if (inst->type == module::core::graphics::ui::ui_instruction_t::TABBAR)
            {
                has_tabbar = true;
                tabbar_name = inst->tabbar_title;
                break;
            }
        }
        if (has_tabbar && BeginTabBar(tabbar_name.c_str()))
        {
            std::unordered_map<std::string, std::vector<module::core::graphics::ui::ui_instruction_t*>> tab_content;
            for (auto* inst : instructions)
            {
                if (!inst->parent_tabbar.empty())
                    tab_content[inst->parent_tabbar].push_back(inst);
            }
            for (auto* inst : instructions)
            {
                if (inst->type == module::core::graphics::ui::ui_instruction_t::TABITEM &&
                    BeginTabItem(inst->tabitem_title.c_str()))
                {
                    auto it = tab_content.find(inst->tabitem_title);
                    if (it != tab_content.end())
                    {
                        for (auto* ci : it->second)
                            render_instruction(ci, window_name);
                    }
                    EndTabItem();
                }
            }
            EndTabBar();
        }
        for (auto* inst : instructions)
        {
            if (inst->parent_tabbar.empty() && inst->type != module::core::graphics::ui::ui_instruction_t::TABBAR)
                render_instruction(inst, window_name);
        }
        End();
    }
}

namespace
{
constexpr ImU32 kBgBlack = IM_COL32(0, 0, 0, 255);
constexpr ImU32 kBgSurface = IM_COL32(8, 8, 10, 255);
constexpr ImU32 kBgActive = IM_COL32(20, 20, 23, 255);
constexpr ImU32 kBgHover = IM_COL32(27, 27, 31, 255);
constexpr ImU32 kBgPrimary = IM_COL32(18, 18, 22, 255);
constexpr ImU32 kBgPrimaryHover = IM_COL32(28, 28, 34, 255);
constexpr ImU32 kBorder = IM_COL32(30, 30, 34, 255);
constexpr ImU32 kBorderStrong = IM_COL32(45, 45, 51, 255);
constexpr ImU32 kTextPrimary = IM_COL32(242, 244, 248, 255);
constexpr ImU32 kTextSecondary = IM_COL32(160, 166, 176, 255);
constexpr ImU32 kTextMuted = IM_COL32(90, 96, 107, 255);
constexpr ImU32 kBlue = IM_COL32(88, 166, 255, 255);
constexpr ImU32 kGreen = IM_COL32(63, 185, 80, 255);
constexpr ImU32 kRed = IM_COL32(248, 81, 73, 255);

struct pending_file_open_t
{
    std::string name;
    std::string content;
};

std::mutex& file_open_mutex()
{
    static std::mutex m;
    return m;
}

std::deque<pending_file_open_t>& file_open_queue()
{
    static std::deque<pending_file_open_t> q;
    return q;
}

void launch_open_file_dialog()
{
    std::thread(
        []()
        {
            wchar_t path[MAX_PATH] = {};
            OPENFILENAMEW ofn{};
            ofn.lStructSize = sizeof(ofn);
            ofn.lpstrFilter = L"Lua Scripts (*.lua;*.luau;*.txt)\0*.lua;*.luau;*.txt\0All Files (*.*)\0*.*\0";
            ofn.lpstrFile = path;
            ofn.nMaxFile = MAX_PATH;
            ofn.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR;
            if (!GetOpenFileNameW(&ofn))
                return;

            std::ifstream in(path, std::ios::binary);
            if (!in)
                return;
            std::ostringstream ss;
            ss << in.rdbuf();
            std::filesystem::path p(path);
            std::lock_guard<std::mutex> lk(file_open_mutex());
            file_open_queue().push_back({p.filename().string(), ss.str()});
        })
        .detach();
}

void launch_save_file_dialog(std::string default_name, std::string content)
{
    std::thread(
        [name = std::move(default_name), data = std::move(content)]()
        {
            wchar_t path[MAX_PATH] = {};
            std::wstring wname(name.begin(), name.end());
            wcsncpy_s(path, wname.c_str(), _TRUNCATE);

            OPENFILENAMEW ofn{};
            ofn.lStructSize = sizeof(ofn);
            ofn.lpstrFilter = L"Lua Scripts (*.lua)\0*.lua\0All Files (*.*)\0*.*\0";
            ofn.lpstrDefExt = L"lua";
            ofn.lpstrFile = path;
            ofn.nMaxFile = MAX_PATH;
            ofn.Flags = OFN_OVERWRITEPROMPT | OFN_NOCHANGEDIR;
            if (!GetSaveFileNameW(&ofn))
                return;

            std::ofstream out(path, std::ios::binary | std::ios::trunc);
            if (out)
                out.write(data.data(), static_cast<std::streamsize>(data.size()));
        })
        .detach();
}

bool contains_icase(const std::string& haystack, const char* needle)
{
    if (!needle || needle[0] == '\0')
        return true;
    const size_t nlen = std::strlen(needle);
    if (nlen > haystack.size())
        return false;
    for (size_t i = 0; i + nlen <= haystack.size(); ++i)
    {
        bool match = true;
        for (size_t j = 0; j < nlen; ++j)
        {
            if (std::tolower(static_cast<unsigned char>(haystack[i + j])) !=
                std::tolower(static_cast<unsigned char>(needle[j])))
            {
                match = false;
                break;
            }
        }
        if (match)
            return true;
    }
    return false;
}

void draw_lua_logo(ImDrawList* dl, ImVec2 center, float radius, ImU32 color)
{
    dl->AddCircleFilled(ImVec2(center.x - radius * 0.08f, center.y + radius * 0.08f), radius * 0.78f, color, 20);
    dl->AddCircleFilled(ImVec2(center.x + radius * 0.25f, center.y - radius * 0.24f), radius * 0.23f, kBgBlack, 12);
    dl->AddCircleFilled(ImVec2(center.x + radius * 0.76f, center.y - radius * 0.74f), radius * 0.21f, color, 12);
}

void draw_atlas_icon(int icon, ImVec2 center, float size, ImU32 tint)
{
    void* atlas = module::core::graphics::ui::c_ui::icon_atlas;
    if (!atlas)
        return;

    const float atlas_w = static_cast<float>(module::core::graphics::ui::icon_atlas_width);
    const float u0 = (icon * module::core::graphics::ui::icon_atlas_cell) / atlas_w;
    const float u1 = ((icon + 1) * module::core::graphics::ui::icon_atlas_cell) / atlas_w;
    const float h = size * 0.5f;
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImTextureID tex = reinterpret_cast<ImTextureID>(atlas);
    dl->AddImage(tex, ImVec2(center.x - h, center.y - h), ImVec2(center.x + h, center.y + h), ImVec2(u0, 0.0f),
                 ImVec2(u1, 1.0f), tint);
    dl->AddImage(tex, ImVec2(center.x - h + 0.65f, center.y - h), ImVec2(center.x + h + 0.65f, center.y + h),
                 ImVec2(u0, 0.0f), ImVec2(u1, 1.0f), tint);
    dl->AddImage(tex, ImVec2(center.x - h, center.y - h + 0.65f), ImVec2(center.x + h, center.y + h + 0.65f),
                 ImVec2(u0, 0.0f), ImVec2(u1, 1.0f), tint);
}

bool atlas_square_btn(const char* id, int icon, float size, bool active, const char* tooltip)
{
    ImDrawList* dl = ImGui::GetWindowDrawList();
    ImVec2 p = ImGui::GetCursorScreenPos();
    const bool clicked = ImGui::InvisibleButton(id, ImVec2(size, size));
    const bool hovered = ImGui::IsItemHovered();

    if (active)
        dl->AddRectFilled(p, ImVec2(p.x + size, p.y + size), kBgActive, 4.0f);
    else if (hovered)
        dl->AddRectFilled(p, ImVec2(p.x + size, p.y + size), kBgHover, 4.0f);

    if (active)
        dl->AddRect(p, ImVec2(p.x + size, p.y + size), kBorderStrong, 4.0f);

    const ImU32 tint = (active || hovered) ? IM_COL32(250, 252, 255, 255) : IM_COL32(185, 192, 204, 255);
    draw_atlas_icon(icon, ImVec2(p.x + size * 0.5f, p.y + size * 0.5f), size * 0.72f, tint);

    if (hovered && tooltip && tooltip[0] != '\0')
        ImGui::SetTooltip("%s", tooltip);
    return clicked;
}

enum class vec_icon
{
    terminal,
    pulse,
    settings,
    minimize,
    close,
    play,
    trash,
    clipboard,
    folder,
    save,
    plug,
    search
};

void draw_vec_icon(ImDrawList* dl, vec_icon icon, ImVec2 c, float s, ImU32 col)
{
    const float h = s * 0.5f;
    switch (icon)
    {
    case vec_icon::terminal:
        dl->AddRect(ImVec2(c.x - h, c.y - h * 0.85f), ImVec2(c.x + h, c.y + h * 0.85f), col, 2.0f, 0, 1.3f);
        dl->AddLine(ImVec2(c.x - h * 0.55f, c.y - h * 0.25f), ImVec2(c.x - h * 0.15f, c.y + h * 0.05f), col, 1.4f);
        dl->AddLine(ImVec2(c.x - h * 0.15f, c.y + h * 0.05f), ImVec2(c.x - h * 0.55f, c.y + h * 0.35f), col, 1.4f);
        dl->AddLine(ImVec2(c.x + h * 0.05f, c.y + h * 0.35f), ImVec2(c.x + h * 0.55f, c.y + h * 0.35f), col, 1.4f);
        break;
    case vec_icon::pulse:
    {
        ImVec2 pts[6] = {
            ImVec2(c.x - h, c.y),
            ImVec2(c.x - h * 0.45f, c.y),
            ImVec2(c.x - h * 0.18f, c.y - h * 0.65f),
            ImVec2(c.x + h * 0.18f, c.y + h * 0.65f),
            ImVec2(c.x + h * 0.45f, c.y),
            ImVec2(c.x + h, c.y),
        };
        dl->AddPolyline(pts, 6, col, 0, 1.4f);
        break;
    }
    case vec_icon::settings:
        dl->AddCircle(c, h * 0.38f, col, 14, 1.4f);
        for (int i = 0; i < 8; ++i)
        {
            const float a = static_cast<float>(i) * 0.78539816f;
            dl->AddLine(ImVec2(c.x + std::cos(a) * h * 0.62f, c.y + std::sin(a) * h * 0.62f),
                        ImVec2(c.x + std::cos(a) * h * 0.92f, c.y + std::sin(a) * h * 0.92f), col, 1.4f);
        }
        break;
    case vec_icon::minimize:
        dl->AddLine(ImVec2(c.x - h * 0.72f, c.y), ImVec2(c.x + h * 0.72f, c.y), col, 1.9f);
        break;
    case vec_icon::close:
        dl->AddLine(ImVec2(c.x - h * 0.55f, c.y - h * 0.55f), ImVec2(c.x + h * 0.55f, c.y + h * 0.55f), col, 1.8f);
        dl->AddLine(ImVec2(c.x + h * 0.55f, c.y - h * 0.55f), ImVec2(c.x - h * 0.55f, c.y + h * 0.55f), col, 1.8f);
        break;
    case vec_icon::play:
        dl->AddTriangleFilled(ImVec2(c.x - h * 0.45f, c.y - h * 0.68f), ImVec2(c.x + h * 0.72f, c.y),
                              ImVec2(c.x - h * 0.45f, c.y + h * 0.68f), col);
        break;
    case vec_icon::trash:
        dl->AddLine(ImVec2(c.x - h * 0.75f, c.y - h * 0.45f), ImVec2(c.x + h * 0.75f, c.y - h * 0.45f), col, 1.85f);
        dl->AddRect(ImVec2(c.x - h * 0.28f, c.y - h * 0.80f), ImVec2(c.x + h * 0.28f, c.y - h * 0.45f), col, 1.0f, 0,
                    1.75f);
        dl->AddRect(ImVec2(c.x - h * 0.55f, c.y - h * 0.45f), ImVec2(c.x + h * 0.55f, c.y + h * 0.75f), col, 1.5f, 0,
                    1.75f);
        break;
    case vec_icon::clipboard:
        dl->AddRect(ImVec2(c.x - h * 0.35f, c.y - h * 0.85f), ImVec2(c.x + h * 0.35f, c.y - h * 0.48f), col, 1.0f, 0,
                    1.75f);
        dl->AddRect(ImVec2(c.x - h * 0.62f, c.y - h * 0.62f), ImVec2(c.x + h * 0.62f, c.y + h * 0.80f), col, 1.8f, 0,
                    1.75f);
        break;
    case vec_icon::folder:
    {
        ImVec2 pts[6] = {
            ImVec2(c.x - h * 0.80f, c.y - h * 0.55f),
            ImVec2(c.x - h * 0.20f, c.y - h * 0.55f),
            ImVec2(c.x, c.y - h * 0.30f),
            ImVec2(c.x + h * 0.80f, c.y - h * 0.30f),
            ImVec2(c.x + h * 0.80f, c.y + h * 0.62f),
            ImVec2(c.x - h * 0.80f, c.y + h * 0.62f),
        };
        dl->AddPolyline(pts, 6, col, ImDrawFlags_Closed, 1.8f);
        break;
    }
    case vec_icon::save:
        dl->AddRect(ImVec2(c.x - h * 0.72f, c.y - h * 0.72f), ImVec2(c.x + h * 0.72f, c.y + h * 0.72f), col, 1.5f, 0,
                    1.8f);
        dl->AddRect(ImVec2(c.x - h * 0.36f, c.y - h * 0.72f), ImVec2(c.x + h * 0.30f, c.y - h * 0.20f), col, 0.0f, 0,
                    1.6f);
        dl->AddRect(ImVec2(c.x - h * 0.42f, c.y + h * 0.14f), ImVec2(c.x + h * 0.42f, c.y + h * 0.72f), col, 0.0f, 0,
                    1.6f);
        break;
    case vec_icon::plug:
        dl->AddCircleFilled(c, h * 0.45f, col, 16);
        dl->AddCircle(c, h * 0.78f, IM_COL32(63, 185, 80, 90), 16, 1.5f);
        break;
    case vec_icon::search:
        dl->AddCircle(ImVec2(c.x - h * 0.18f, c.y - h * 0.18f), h * 0.52f, col, 16, 1.8f);
        dl->AddLine(ImVec2(c.x + h * 0.22f, c.y + h * 0.22f), ImVec2(c.x + h * 0.75f, c.y + h * 0.75f), col, 1.9f);
        break;
    }
}

bool icon_square_btn(const char* id, vec_icon icon, float size, bool active, const char* tooltip, bool outlined = true,
                     ImU32 forced_tint = 0)
{
    ImDrawList* dl = ImGui::GetWindowDrawList();
    ImVec2 p = ImGui::GetCursorScreenPos();
    const bool clicked = ImGui::InvisibleButton(id, ImVec2(size, size));
    const bool hovered = ImGui::IsItemHovered();

    if (active)
        dl->AddRectFilled(p, ImVec2(p.x + size, p.y + size), kBgActive, 4.0f);
    else if (hovered)
        dl->AddRectFilled(p, ImVec2(p.x + size, p.y + size), kBgHover, 4.0f);
    else if (outlined)
        dl->AddRectFilled(p, ImVec2(p.x + size, p.y + size), kBgSurface, 4.0f);

    if (active || outlined)
        dl->AddRect(p, ImVec2(p.x + size, p.y + size), (active || hovered) ? kBorderStrong : kBorder, 4.0f);

    ImU32 tint = forced_tint ? forced_tint : ((active || hovered) ? kTextPrimary : kTextSecondary);
    draw_vec_icon(dl, icon, ImVec2(p.x + size * 0.5f, p.y + size * 0.5f), size * 0.48f, tint);

    if (hovered && tooltip && tooltip[0] != '\0')
        ImGui::SetTooltip("%s", tooltip);
    return clicked;
}

bool execute_primary_btn(const char* id, float height, float scale)
{
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const char* label = "Execute";
    const ImVec2 text_sz = ImGui::CalcTextSize(label);
    const float icon_sz = 10.5f * scale;
    const float pad_x = 11.0f * scale;
    const float gap = 6.0f * scale;
    const float width = pad_x + icon_sz + gap + text_sz.x + pad_x;

    ImVec2 p = ImGui::GetCursorScreenPos();
    const bool clicked = ImGui::InvisibleButton(id, ImVec2(width, height));
    const bool hovered = ImGui::IsItemHovered();

    dl->AddRectFilled(p, ImVec2(p.x + width, p.y + height), hovered ? kBgPrimaryHover : kBgPrimary, 4.0f);
    dl->AddRect(p, ImVec2(p.x + width, p.y + height), hovered ? IM_COL32(68, 68, 78, 255) : kBorderStrong, 4.0f);

    draw_vec_icon(dl, vec_icon::play, ImVec2(p.x + pad_x + icon_sz * 0.5f, p.y + height * 0.5f), icon_sz,
                  IM_COL32(255, 255, 255, 255));
    dl->AddText(ImVec2(p.x + pad_x + icon_sz + gap, p.y + (height - text_sz.y) * 0.5f), IM_COL32(255, 255, 255, 255),
                label);
    return clicked;
}

struct explorer_entry_t
{
    std::string name;
    std::string source;
    std::filesystem::path disk_path;
};

std::vector<explorer_entry_t> collect_explorer_scripts()
{
    std::vector<explorer_entry_t> out;
    if (!Shared::workspace_folder.empty())
    {
        std::error_code ec;
        if (std::filesystem::exists(Shared::workspace_folder, ec))
        {
            for (const auto& entry : std::filesystem::directory_iterator(Shared::workspace_folder, ec))
            {
                if (!entry.is_regular_file(ec))
                    continue;
                std::string ext = entry.path().extension().string();
                std::transform(ext.begin(), ext.end(), ext.begin(),
                               [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
                if (ext == ".lua" || ext == ".luau")
                    out.push_back({entry.path().filename().string(), {}, entry.path()});
            }
        }
    }
    for (int i = 0; i < IM_ARRAYSIZE(script_labels); ++i)
        out.push_back({script_labels[i], script_sources[i], {}});
    return out;
}
} // namespace

void module::core::graphics::ui::c_ui::draw()
{
    using namespace ImGui;

    // Drain any files opened from the background Win32 file dialog.
    {
        std::deque<pending_file_open_t> opened;
        {
            std::lock_guard<std::mutex> lk(file_open_mutex());
            opened.swap(file_open_queue());
        }
        for (auto& f : opened)
            add_tab(f.name, f.content);
    }

    static int active_view = 0; // 0 = Editor, 1 = Output, 2 = Settings
    static bool auto_scroll = true;
    static char log_filter[64] = "";
    static char explorer_filter[64] = "";
    static std::vector<explorer_entry_t> cached_scripts;
    static auto last_scan = std::chrono::steady_clock::time_point{};

    const auto now = std::chrono::steady_clock::now();
    if (cached_scripts.empty() || now - last_scan > std::chrono::seconds(2))
    {
        cached_scripts = collect_explorer_scripts();
        last_scan = now;
    }

    const float scale = c_graphics::dpi_scale;
    const float topbar_h = 38.0f * scale;
    const float tabstrip_h = 34.0f * scale;
    const float bottombar_h = 40.0f * scale;
    const float sidebar_w = 210.0f * scale;

    SetNextWindowSizeConstraints(ImVec2(540.0f * scale, 320.0f * scale), ImVec2(FLT_MAX, FLT_MAX));

    static bool placed_once = false;
    if (!placed_once)
    {
        placed_once = true;
        ImGuiViewport* viewport = GetMainViewport();
        ImVec2 desired = ImVec2(820.0f * scale, 460.0f * scale);
        if (desired.x > viewport->WorkSize.x - 40.0f * scale)
            desired.x = ImMax(540.0f * scale, viewport->WorkSize.x - 40.0f * scale);
        if (desired.y > viewport->WorkSize.y - 40.0f * scale)
            desired.y = ImMax(320.0f * scale, viewport->WorkSize.y - 40.0f * scale);
        SetNextWindowSize(desired, ImGuiCond_Always);
        SetNextWindowPos(ImVec2(viewport->WorkPos.x + (viewport->WorkSize.x - desired.x) * 0.5f,
                                viewport->WorkPos.y + (viewport->WorkSize.y - desired.y) * 0.5f),
                         ImGuiCond_Always);
    }

    PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 0.0f));
    PushStyleColor(ImGuiCol_WindowBg, ImVec4(0.0f, 0.0f, 0.0f, 1.0f));
    PushStyleColor(ImGuiCol_Border, ImVec4(0.176f, 0.176f, 0.200f, 1.0f));

    if (Begin("##orion_root", nullptr,
              ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoScrollbar))
    {
        ImDrawList* dl = GetWindowDrawList();
        const ImVec2 origin = GetWindowPos();
        const ImVec2 size = GetWindowSize();

        // ── Top Bar (38px) ──
        {
            const float btn_sz = 26.0f * scale;
            const float btn_y = origin.y + (topbar_h - btn_sz) * 0.5f;

            // Bold ORION wordmark (no decorative icon)
            ImFont* bold_font = GetIO().Fonts->Fonts.Size > 2 ? GetIO().Fonts->Fonts[2] : GetFont();
            const float brand_sz = bold_font->FontSize;
            dl->AddText(bold_font, brand_sz, ImVec2(origin.x + 14.0f * scale, origin.y + (topbar_h - brand_sz) * 0.5f),
                        kTextPrimary, ModuleInfo::BrandTitle);

            const float brand_w = bold_font->CalcTextSizeA(brand_sz, FLT_MAX, 0.0f, ModuleInfo::BrandTitle).x;
            const float ver_sz = GetFontSize() * 0.85f;
            const float ver_x = origin.x + 20.0f * scale + brand_w;
            dl->AddText(GetFont(), ver_sz, ImVec2(ver_x, origin.y + (topbar_h - ver_sz) * 0.5f),
                        kTextSecondary, ModuleInfo::VersionLabel);

            // Center nav using Hugeicons atlas (Editor, Output, Settings)
            const float nav_gap = 4.0f * scale;
            const float nav_total = btn_sz * 3.0f + nav_gap * 2.0f;
            const float nav_x = origin.x + (size.x - nav_total) * 0.5f;

            SetCursorScreenPos(ImVec2(nav_x, btn_y));
            if (atlas_square_btn("##nav_editor", ICON_CODE, btn_sz, active_view == 0, "Editor"))
                active_view = 0;
            SetCursorScreenPos(ImVec2(nav_x + btn_sz + nav_gap, btn_y));
            if (atlas_square_btn("##nav_output", ICON_TERMINAL, btn_sz, active_view == 1, "Output"))
                active_view = 1;
            SetCursorScreenPos(ImVec2(nav_x + (btn_sz + nav_gap) * 2.0f, btn_y));
            if (atlas_square_btn("##nav_settings", ICON_SETTINGS, btn_sz, active_view == 2, "Settings"))
                active_view = 2;

            // Right window controls (minimize / close -> hide overlay)
            const float right_x = origin.x + size.x - 10.0f * scale - btn_sz * 2.0f - 2.0f * scale;
            SetCursorScreenPos(ImVec2(right_x, btn_y));
            if (icon_square_btn("##win_min", vec_icon::minimize, btn_sz, false, "Hide (Insert)", false))
                c_graphics::show_ui = false;
            SetCursorScreenPos(ImVec2(right_x + btn_sz + 2.0f * scale, btn_y));
            if (atlas_square_btn("##win_close", ICON_CLOSE, btn_sz, false, "Close"))
                c_graphics::show_ui = false;

            // Drag handle across the brand/empty topbar region
            SetCursorScreenPos(origin);
            InvisibleButton("##topbar_drag_l", ImVec2(nav_x - origin.x - 6.0f * scale, topbar_h));
            if (IsItemActive() && IsMouseDragging(ImGuiMouseButton_Left))
            {
                ImVec2 delta = GetIO().MouseDelta;
                SetWindowPos(ImVec2(origin.x + delta.x, origin.y + delta.y));
            }
            const float drag_r_start = nav_x + nav_total + 6.0f * scale;
            if (right_x > drag_r_start + 8.0f * scale)
            {
                SetCursorScreenPos(ImVec2(drag_r_start, origin.y));
                InvisibleButton("##topbar_drag_r", ImVec2(right_x - drag_r_start - 4.0f * scale, topbar_h));
                if (IsItemActive() && IsMouseDragging(ImGuiMouseButton_Left))
                {
                    ImVec2 delta = GetIO().MouseDelta;
                    SetWindowPos(ImVec2(origin.x + delta.x, origin.y + delta.y));
                }
            }

            dl->AddLine(ImVec2(origin.x, origin.y + topbar_h), ImVec2(origin.x + size.x, origin.y + topbar_h), kBorder,
                        1.0f);
        }

        const float body_y = origin.y + topbar_h;
        const float body_h = size.y - topbar_h;
        const bool show_sidebar = (active_view == 0);
        const float main_w = show_sidebar ? ImMax(200.0f * scale, size.x - sidebar_w) : size.x;

        // ── Main Left Pane ──
        SetCursorScreenPos(ImVec2(origin.x, body_y));
        BeginChild("##main_pane", ImVec2(main_w, body_h), false, ImGuiWindowFlags_NoScrollbar);
        {
            ImDrawList* mdl = GetWindowDrawList();
            const ImVec2 m_org = GetWindowPos();

            if (active_view == 0)
            {
                // Custom 34px Tab Strip with Lua logo
                BeginChild("##tabstrip", ImVec2(main_w, tabstrip_h), false,
                           ImGuiWindowFlags_NoScrollbar | ImGuiWindowFlags_HorizontalScrollbar);
                {
                    ImDrawList* tdl = GetWindowDrawList();
                    float tx = GetWindowPos().x;
                    const float ty = GetWindowPos().y;
                    int tab_to_close = -1;

                    for (int i = 0; i < static_cast<int>(editor_tabs.size()); ++i)
                    {
                        const bool is_active = (i == active_tab);
                        const std::string& label = editor_tabs[i].name;
                        const ImVec2 tsz = CalcTextSize(label.c_str());
                        const float logo_r = 5.5f * scale;
                        const float pad_l = 10.0f * scale;
                        const float close_w = editor_tabs.size() > 1 ? 18.0f * scale : 0.0f;
                        const float tab_w = pad_l + logo_r * 2.0f + 7.0f * scale + tsz.x + 8.0f * scale + close_w;

                        SetCursorScreenPos(ImVec2(tx, ty));
                        char tab_id[32];
                        snprintf(tab_id, sizeof(tab_id), "##tab_%d", i);
                        if (InvisibleButton(tab_id, ImVec2(tab_w - close_w, tabstrip_h)))
                            active_tab = i;
                        const bool tab_hov = IsItemHovered();

                        if (is_active || tab_hov)
                            tdl->AddRectFilled(ImVec2(tx, ty), ImVec2(tx + tab_w, ty + tabstrip_h), kBgSurface);

                        draw_lua_logo(tdl, ImVec2(tx + pad_l + logo_r, ty + tabstrip_h * 0.5f), logo_r,
                                      is_active ? kBlue : kTextMuted);
                        tdl->AddText(
                            ImVec2(tx + pad_l + logo_r * 2.0f + 7.0f * scale, ty + (tabstrip_h - tsz.y) * 0.5f),
                            is_active ? kTextPrimary : kTextMuted, label.c_str());

                        if (editor_tabs.size() > 1)
                        {
                            const float cx = tx + tab_w - close_w;
                            SetCursorScreenPos(ImVec2(cx, ty + (tabstrip_h - 18.0f * scale) * 0.5f));
                            char close_id[32];
                            snprintf(close_id, sizeof(close_id), "##tabx_%d", i);
                            if (InvisibleButton(close_id, ImVec2(16.0f * scale, 18.0f * scale)))
                                tab_to_close = i;
                            const bool x_hov = IsItemHovered();
                            draw_vec_icon(tdl, vec_icon::close, ImVec2(cx + 8.0f * scale, ty + tabstrip_h * 0.5f),
                                          8.0f * scale, x_hov ? kTextPrimary : kTextMuted);
                        }

                        tdl->AddLine(ImVec2(tx + tab_w, ty), ImVec2(tx + tab_w, ty + tabstrip_h), kBorder, 1.0f);
                        tx += tab_w;
                    }

                    // "+" add tab button
                    const float add_w = 34.0f * scale;
                    SetCursorScreenPos(ImVec2(tx, ty));
                    if (InvisibleButton("##tab_add", ImVec2(add_w, tabstrip_h)))
                        add_tab();
                    const bool add_hov = IsItemHovered();
                    if (add_hov)
                        tdl->AddRectFilled(ImVec2(tx, ty), ImVec2(tx + add_w, ty + tabstrip_h), kBgSurface);
                    const ImVec2 plus_sz = CalcTextSize("+");
                    tdl->AddText(ImVec2(tx + (add_w - plus_sz.x) * 0.5f, ty + (tabstrip_h - plus_sz.y) * 0.5f),
                                 add_hov ? kTextPrimary : kTextMuted, "+");

                    if (tab_to_close != -1)
                        close_tab(tab_to_close);
                }
                EndChild();

                mdl->AddLine(ImVec2(m_org.x, m_org.y + tabstrip_h), ImVec2(m_org.x + main_w, m_org.y + tabstrip_h),
                             kBorder, 1.0f);

                // Full-bleed Code Editor (Consolas if loaded)
                const float editor_h = body_h - tabstrip_h - bottombar_h;
                SetCursorScreenPos(ImVec2(m_org.x, m_org.y + tabstrip_h + 1.0f));
                ImFont* mono = GetIO().Fonts->Fonts.Size > 1 ? GetIO().Fonts->Fonts[1] : nullptr;
                if (mono)
                    PushFont(mono);
                if (active_tab >= 0 && active_tab < static_cast<int>(editor_tabs.size()))
                    editor_tabs[active_tab].editor.Render("##editor", ImVec2(main_w, editor_h - 1.0f), false);
                if (mono)
                    PopFont();

                // Bottom Bar (40px)
                const float bbar_y = m_org.y + body_h - bottombar_h;
                mdl->AddLine(ImVec2(m_org.x, bbar_y), ImVec2(m_org.x + main_w, bbar_y), kBorder, 1.0f);

                const float act_sz = 28.0f * scale;
                const float act_y = bbar_y + (bottombar_h - act_sz) * 0.5f;

                // Right action buttons: [▶ Execute] [Trash] [Clipboard] [Open] [Save]
                const float gap = 5.0f * scale;
                const float exec_w =
                    11.0f * scale + 10.5f * scale + 6.0f * scale + CalcTextSize("Execute").x + 11.0f * scale;
                const float total_act_w = exec_w + (act_sz + gap) * 4.0f;
                float ax = m_org.x + main_w - 10.0f * scale - total_act_w;

                SetCursorScreenPos(ImVec2(ax, act_y));
                if (execute_primary_btn("##act_exec", act_sz, scale) && active_tab >= 0 &&
                    active_tab < static_cast<int>(editor_tabs.size()))
                {
                    execute_script(editor_tabs[active_tab].editor.GetText());
                }
                ax += exec_w + gap;

                SetCursorScreenPos(ImVec2(ax, act_y));
                if (icon_square_btn("##act_clear", vec_icon::trash, act_sz, false, "Clear") && active_tab >= 0 &&
                    active_tab < static_cast<int>(editor_tabs.size()))
                {
                    editor_tabs[active_tab].editor.SetText("");
                }
                ax += act_sz + gap;

                SetCursorScreenPos(ImVec2(ax, act_y));
                if (icon_square_btn("##act_clip", vec_icon::clipboard, act_sz, false, "Execute Clipboard"))
                {
                    const char* clip = GetClipboardText();
                    if (clip)
                        execute_script(clip);
                }
                ax += act_sz + gap;

                SetCursorScreenPos(ImVec2(ax, act_y));
                if (icon_square_btn("##act_open", vec_icon::folder, act_sz, false, "Open File"))
                    launch_open_file_dialog();
                ax += act_sz + gap;

                SetCursorScreenPos(ImVec2(ax, act_y));
                if (icon_square_btn("##act_save", vec_icon::save, act_sz, false, "Save File") && active_tab >= 0 &&
                    active_tab < static_cast<int>(editor_tabs.size()))
                {
                    launch_save_file_dialog(editor_tabs[active_tab].name, editor_tabs[active_tab].editor.GetText());
                }
            }
            else if (active_view == 1)
            {
                // Output toolbar (34px): filter on left, Auto scroll + Copy + Clear right-aligned
                const float bar_pad = 10.0f * scale;
                const float btn_w = 56.0f * scale;
                const float btn_h = 24.0f * scale;
                const float gap = 8.0f * scale;
                const float chk_w = GetFrameHeight() + GetStyle().ItemInnerSpacing.x + CalcTextSize("Auto scroll").x;
                const float right_group_w = chk_w + gap + btn_w + gap + btn_w;
                const float right_start_x = m_org.x + main_w - bar_pad - right_group_w;
                const float ctrl_y = m_org.y + (tabstrip_h - btn_h) * 0.5f;

                SetCursorScreenPos(ImVec2(m_org.x + bar_pad, ctrl_y));
                SetNextItemWidth(
                    ImMax(120.0f * scale, ImMin(220.0f * scale, right_start_x - (m_org.x + bar_pad) - gap)));
                InputTextWithHint("##log_filter", "Filter output...", log_filter, sizeof(log_filter));

                SetCursorScreenPos(ImVec2(right_start_x, m_org.y + (tabstrip_h - GetFrameHeight()) * 0.5f));
                Checkbox("Auto scroll", &auto_scroll);

                SetCursorScreenPos(ImVec2(right_start_x + chk_w + gap, ctrl_y));
                if (Button("Copy", ImVec2(btn_w, btn_h)))
                {
                    const auto& logs = log_mgr.snapshot();
                    std::string out;
                    for (const auto& l : logs)
                    {
                        out += l.content;
                        out += '\n';
                    }
                    SetClipboardText(out.c_str());
                }

                SetCursorScreenPos(ImVec2(right_start_x + chk_w + gap + btn_w + gap, ctrl_y));
                if (Button("Clear", ImVec2(btn_w, btn_h)))
                    log_mgr.clear_log_info();

                mdl->AddLine(ImVec2(m_org.x, m_org.y + tabstrip_h), ImVec2(m_org.x + main_w, m_org.y + tabstrip_h),
                             kBorder, 1.0f);

                SetCursorScreenPos(ImVec2(m_org.x, m_org.y + tabstrip_h + 1.0f));
                PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(14.0f * scale, 10.0f * scale));
                PushStyleVar(ImGuiStyleVar_ScrollbarSize, 10.0f * scale);
                PushStyleColor(ImGuiCol_ScrollbarBg, ImVec4(0.03f, 0.03f, 0.04f, 1.0f));
                PushStyleColor(ImGuiCol_ScrollbarGrab, ImVec4(0.24f, 0.25f, 0.29f, 1.0f));
                PushStyleColor(ImGuiCol_ScrollbarGrabHovered, ImVec4(0.36f, 0.38f, 0.44f, 1.0f));
                if (BeginChild("##log_scroll", ImVec2(main_w, body_h - tabstrip_h - 3.0f), false,
                               ImGuiWindowFlags_HorizontalScrollbar | ImGuiWindowFlags_AlwaysHorizontalScrollbar |
                                   ImGuiWindowFlags_AlwaysUseWindowPadding))
                {
                    ImFont* mono = GetIO().Fonts->Fonts.Size > 1 ? GetIO().Fonts->Fonts[1] : nullptr;
                    if (mono)
                        PushFont(mono);
                    const auto& logs = log_mgr.snapshot();
                    const bool has_filter = log_filter[0] != '\0';
                    for (const auto& l : logs)
                    {
                        if (!l.visible)
                            continue;
                        if (has_filter && !contains_icase(l.content, log_filter))
                            continue;
                        PushStyleColor(ImGuiCol_Text, l.color);
                        TextUnformatted(l.content.c_str());
                        PopStyleColor();
                    }
                    if (auto_scroll && GetScrollY() >= GetScrollMaxY() - 10.0f)
                        SetScrollHereY(1.0f);
                    if (mono)
                        PopFont();
                }
                EndChild();
                PopStyleColor(3);
                PopStyleVar(2);
            }
            else
            {
                // Settings View
                PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(22.0f * scale, 18.0f * scale));
                BeginChild("##settings_scroll", ImVec2(main_w, body_h), false, ImGuiWindowFlags_AlwaysUseWindowPadding);
                {
                    const float content_w = GetContentRegionAvail().x;
                    Text("Toggle overlay");
                    SameLine(content_w - 115.0f * scale);
                    TextDisabled("Insert / End / F2");
                    Separator();
                    Spacing();

                    bool afk = antiafk::enabled.load();
                    Text("Anti-AFK");
                    SameLine(content_w - 24.0f * scale);
                    if (Checkbox("##antiafk", &afk))
                        antiafk::set_enabled(afk);
                    TextDisabled("Prevent idle disconnect while in game");
                    Separator();
                    Spacing();

                    Text("Unload module");
                    SameLine(content_w - 72.0f * scale);
                    PushStyleColor(ImGuiCol_Text, ImVec4(0.973f, 0.318f, 0.286f, 1.0f));
                    if (Button("Unload", ImVec2(72.0f * scale, 26.0f * scale)))
                        exit(0);
                    PopStyleColor();
                    TextDisabled("Detach and exit process");
                }
                EndChild();
                PopStyleVar();
            }
        }
        EndChild();

        if (show_sidebar)
        {
            // Vertical hairline divider between main pane and right explorer
            dl->AddLine(ImVec2(origin.x + main_w, body_y), ImVec2(origin.x + main_w, origin.y + size.y), kBorder, 1.0f);

            // ── Right Explorer Sidebar (flat script list, no section headers) ──
            SetCursorScreenPos(ImVec2(origin.x + main_w + 1.0f, body_y));
            BeginChild("##explorer", ImVec2(sidebar_w - 1.0f, body_h), false, ImGuiWindowFlags_NoScrollbar);
            {
                ImDrawList* edl = GetWindowDrawList();
                const ImVec2 e_org = GetWindowPos();

                // Search bar (34px)
                draw_vec_icon(edl, vec_icon::search, ImVec2(e_org.x + 16.0f * scale, e_org.y + tabstrip_h * 0.5f),
                              12.0f * scale, kTextMuted);
                SetCursorScreenPos(ImVec2(e_org.x + 28.0f * scale, e_org.y + (tabstrip_h - 22.0f * scale) * 0.5f));
                PushStyleColor(ImGuiCol_FrameBg, ImVec4(0.0f, 0.0f, 0.0f, 0.0f));
                PushStyleColor(ImGuiCol_FrameBgHovered, ImVec4(0.0f, 0.0f, 0.0f, 0.0f));
                PushStyleColor(ImGuiCol_FrameBgActive, ImVec4(0.0f, 0.0f, 0.0f, 0.0f));
                SetNextItemWidth(sidebar_w - 36.0f * scale);
                InputTextWithHint("##exp_search", "Search scripts...", explorer_filter, sizeof(explorer_filter));
                PopStyleColor(3);

                edl->AddLine(ImVec2(e_org.x, e_org.y + tabstrip_h), ImVec2(e_org.x + sidebar_w, e_org.y + tabstrip_h),
                             kBorder, 1.0f);

                // Flat script list (UI sans-serif font + small Lua icon)
                SetCursorScreenPos(ImVec2(e_org.x, e_org.y + tabstrip_h + 1.0f));
                PushStyleVar(ImGuiStyleVar_ItemSpacing, ImVec2(0.0f, 0.0f));
                BeginChild("##exp_list", ImVec2(sidebar_w - 1.0f, body_h - tabstrip_h - 1.0f), false);
                {
                    ImDrawList* ldl = GetWindowDrawList();
                    const float row_h = 28.0f * scale;
                    const float logo_r = 5.0f * scale;
                    for (size_t i = 0; i < cached_scripts.size(); ++i)
                    {
                        const auto& item = cached_scripts[i];
                        if (!contains_icase(item.name, explorer_filter))
                            continue;

                        ImVec2 rp = GetCursorScreenPos();
                        char row_id[32];
                        snprintf(row_id, sizeof(row_id), "##exp_%zu", i);
                        const bool clicked = InvisibleButton(row_id, ImVec2(sidebar_w - 2.0f, row_h));
                        const bool hovered = IsItemHovered();

                        if (hovered)
                            ldl->AddRectFilled(rp, ImVec2(rp.x + sidebar_w - 2.0f, rp.y + row_h), kBgActive);

                        draw_lua_logo(ldl, ImVec2(rp.x + 14.0f * scale + logo_r, rp.y + row_h * 0.5f), logo_r,
                                      hovered ? kBlue : kTextMuted);
                        ldl->AddText(ImVec2(rp.x + 14.0f * scale + logo_r * 2.0f + 8.0f * scale,
                                            rp.y + (row_h - GetFontSize()) * 0.5f),
                                     hovered ? kTextPrimary : kTextSecondary, item.name.c_str());

                        if (clicked)
                        {
                            std::string content = item.source;
                            if (content.empty() && !item.disk_path.empty())
                            {
                                std::ifstream in(item.disk_path, std::ios::binary);
                                if (in)
                                {
                                    std::ostringstream ss;
                                    ss << in.rdbuf();
                                    content = ss.str();
                                }
                            }
                            add_tab(item.name, content);
                            active_view = 0;
                        }
                    }
                }
                EndChild();
                PopStyleVar();
            }
            EndChild();
        }
    }
    End();

    PopStyleColor(2);
    PopStyleVar();
}
