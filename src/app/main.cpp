// GLFW + Dear ImGui 查看器：加载 PMX / VPD，GPU 蒙皮渲染、物理演算与参数面板。
#ifdef _WIN32
// 先关掉 min/max 宏，否则 windows.h 会把 std::max 展开破坏标准库调用。
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <commdlg.h>
#include <dwmapi.h>
#endif

#include <GLFW/glfw3.h>
#include <imgui.h>
#include <imgui_impl_glfw.h>
#include <imgui_impl_opengl3.h>

#ifdef _WIN32
#define GLFW_EXPOSE_NATIVE_WIN32
#include <GLFW/glfw3native.h>
#endif

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <exception>
#include <iterator>
#include <memory>
#include <new>
#include <optional>
#include <string>
#include <vector>

#include "app/api.hpp"
#include "app/camera.hpp"
#include "app/modules.hpp"
#include "app/panels.hpp"
#include "app/plugin.hpp"
#include "app/profiler.hpp"
#include "app/theme.hpp"
#include "app/timeline.hpp"
#include "app/ui_scale.hpp"
#include "app/viewer.hpp"
#include "core/fs.hpp"
#include "core/morph.hpp"
#include "core/name_zh.hpp"
#include "core/pmx.hpp"
#include "core/pose.hpp"
#include "core/utf8_args.hpp"
#include "core/vpd.hpp"
#include "gpu/gl_api.hpp"
#include "gpu/renderer.hpp"
#ifdef PMX_ENABLE_PHYSICS
#include "physics/physics.hpp"
#endif


// 系统文件对话框（资源管理器）的过滤器：字符串内用 \0 分隔项，末尾再补一个 \0。
const wchar_t* kPmxFilter = L"PMX 模型 (*.pmx)\0*.pmx\0所有文件 (*.*)\0*.*\0";
const wchar_t* kVpdFilter = L"VPD 姿态 (*.vpd)\0*.vpd\0所有文件 (*.*)\0*.*\0";
const wchar_t* kVmdFilter = L"VMD 动作 (*.vmd)\0*.vmd\0所有文件 (*.*)\0*.*\0";

#ifdef _WIN32
HWND g_owner = nullptr;  // 主窗口句柄，让对话框保持模态

std::wstring utf8_to_wide(const std::string& s) {
    if (s.empty()) return std::wstring();
    const int len = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()),
                                        nullptr, 0);
    if (len <= 0) return std::wstring();
    std::wstring out(static_cast<std::size_t>(len), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), out.data(), len);
    return out;
}

std::string wide_to_utf8(const std::wstring& s) {
    if (s.empty()) return std::string();
    const int len = WideCharToMultiByte(CP_UTF8, 0, s.data(), static_cast<int>(s.size()),
                                        nullptr, 0, nullptr, nullptr);
    if (len <= 0) return std::string();
    std::string out(static_cast<std::size_t>(len), '\0');
    WideCharToMultiByte(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), out.data(), len,
                        nullptr, nullptr);
    return out;
}

// 返回空字符串表示用户取消。
std::string pick_open_file(const wchar_t* filter, const wchar_t* title) {
    wchar_t buf[1024] = L"";
    OPENFILENAMEW ofn{};
    ofn.lStructSize = sizeof(ofn);
    ofn.hwndOwner = g_owner;
    ofn.lpstrFilter = filter;
    ofn.lpstrFile = buf;
    ofn.nMaxFile = 1024;
    ofn.lpstrTitle = title;
    ofn.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR;
    if (!GetOpenFileNameW(&ofn)) return std::string();
    return wide_to_utf8(buf);
}

// 支持多选的文件对话框：单选时返回完整路径，多选时解析 "目录\0文件名\0…"。
std::vector<std::string> pick_open_files(const wchar_t* filter, const wchar_t* title) {
    std::vector<std::string> out;
    std::vector<wchar_t> buf(65536, L'\0');
    OPENFILENAMEW ofn{};
    ofn.lStructSize = sizeof(ofn);
    ofn.hwndOwner = g_owner;
    ofn.lpstrFilter = filter;
    ofn.lpstrFile = buf.data();
    ofn.nMaxFile = static_cast<DWORD>(buf.size());
    ofn.lpstrTitle = title;
    ofn.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR |
                OFN_ALLOWMULTISELECT | OFN_EXPLORER;
    if (!GetOpenFileNameW(&ofn)) return out;
    const wchar_t* p = buf.data();
    const std::wstring dir = p;
    p += dir.size() + 1;
    if (*p == L'\0') {
        out.push_back(wide_to_utf8(dir));
        return out;
    }
    const std::wstring sep =
        (!dir.empty() && (dir.back() == L'\\' || dir.back() == L'/')) ? L"" : L"\\";
    while (*p != L'\0') {
        const std::wstring name = p;
        p += name.size() + 1;
        out.push_back(wide_to_utf8(dir + sep + name));
    }
    return out;
}

std::string pick_save_file(const wchar_t* filter, const wchar_t* title,
                           const std::string& default_path, const wchar_t* def_ext) {
    wchar_t buf[1024] = L"";
    const std::wstring init = utf8_to_wide(default_path);
    if (!init.empty())
        wcsncpy_s(buf, init.c_str(), _TRUNCATE);
    OPENFILENAMEW ofn{};
    ofn.lStructSize = sizeof(ofn);
    ofn.hwndOwner = g_owner;
    ofn.lpstrFilter = filter;
    ofn.lpstrFile = buf;
    ofn.nMaxFile = 1024;
    ofn.lpstrTitle = title;
    ofn.lpstrDefExt = def_ext;
    ofn.Flags = OFN_OVERWRITEPROMPT | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR;
    if (!GetSaveFileNameW(&ofn)) return std::string();
    return wide_to_utf8(buf);
}
#else
// 非 Windows 平台没有资源管理器对话框，退回空路径（仍可用拖放）。
std::string pick_open_file(const wchar_t*, const wchar_t*) { return std::string(); }
std::vector<std::string> pick_open_files(const wchar_t*, const wchar_t*) {
    return std::vector<std::string>();
}
std::string pick_save_file(const wchar_t*, const wchar_t*, const std::string&,
                           const wchar_t*) {
    return std::string();
}
#endif


namespace {

// 兜底日志：Windows 下 GUI 子系统没有控制台，异常信息只能写文件。
// 用 C 的 fopen/fputs，避免在 bad_alloc 或退出路径上再次分配内存。
void append_crash_log(const char* text) {
    std::FILE* f = std::fopen("pmxstudio_crash.log", "a");
    if (!f) return;
    std::fputs(text ? text : "", f);
    std::fputc('\n', f);
    std::fclose(f);
}

void on_terminate() {
    if (std::exception_ptr ep = std::current_exception()) {
        try {
            std::rethrow_exception(ep);
        } catch (const std::exception& e) {
            append_crash_log((std::string("terminate: ") + e.what()).c_str());
        } catch (...) {
            append_crash_log("terminate: 未知异常");
        }
    } else {
        append_crash_log("terminate: 没有活动异常");
    }
    std::abort();
}

// 形态权重逐项比较：播放时只有权重变化才重建顶点形态与渲染基底。
bool same_morph_weights(const pmx::MorphWeights& a, const pmx::MorphWeights& b) {
    if (a.size() != b.size()) return false;
    for (std::size_t i = 0; i < a.size(); ++i)
        if (a[i].first != b[i].first || a[i].second != b[i].second) return false;
    return true;
}

}  // namespace


bool Viewer::load_model(const std::string& path, std::string* err) {
    pmx::Model loaded;
    try {
        loaded = pmx::load_pmx(path);
    } catch (const std::exception& e) {
        if (err) *err = e.what();
        return false;
    }

    // 解析成功后、上传新贴图之前先释放旧模型的 GPU 资源与物理世界：
    // 共享内存核显（Intel Arc 等）上，旧贴图和新贴图同时驻留会让每次导入的
    // 内存峰值多出一整份模型，反复导入时容易在第四五个模型上分配失败。
    renderer.release_model();
    pose.reset();
#ifdef PMX_ENABLE_PHYSICS
    physics.release();
#endif
    model = std::move(loaded);

    try {
        pose = std::make_unique<pmx::Pose>(model);
        // 新模型的 IK 还没求过；预览模式下让主循环补解一次。
        ik_dirty = true;
        // 换模型后重建骨骼显示分类（手动覆盖随旧模型一起丢弃）。
        refresh_bone_categories(true);
        // 换模型后附件的锚点骨骼索引失效，直接清掉（含自带骨骼 / 物理运行时）。
        accessory = pmx::Model{};
        accessory_base = pmx::Model{};
        accessory_pose.reset();
        accessory_skin.reset();
#ifdef PMX_ENABLE_PHYSICS
        accessory_physics.reset();
#endif
        accessory_skin_pos.clear();
        accessory_skin_nrm.clear();
        accessory_reset = false;
        accessory_physics_active = false;
        render_model = pmx::Model{};
        accessory_path.clear();
        accessory_loaded = false;
        accessory_bone = -1;
        accessory_vertex_base = 0;
        // 换主模型等同重开场景：额外导入的模型一并清空，避免旧场景残留。
        clear_scene_models();
        morph_values.assign(model.morphs.size(), 0.0f);
        morph_weights.clear();
        morph_dirty = true;
        // 换模型后旧的 VMD 绑定失效，动作随之清空。
        motion.reset();
        motion_binding = pmx::VmdBinding{};
        motion_sources.clear();
        motion_frame = 0.0f;
        motion_playing = false;
        motion_dirty = false;
        vmd_path.clear();
        timeline_clear(*this);
        clear_manual_pose();
        select(SelKind::None, -1);
        undo_stack.clear();
        redo_stack.clear();
        last_coalesce.clear();
        dirty = false;
        model_path = path;

        if (!renderer.upload_model(model, err)) return false;
        {
            pmx::VertexMorphResult vm = pmx::apply_vertex_morphs(model, morph_weights);
            renderer.update_base(model, vm);
        }

        // 相机动作是独立数据，换模型时保留；但相机视角属于视图状态，
        // fit_camera 会重设自由视角，这里先退出相机视角，避免取景框残留。
        camera_view = false;
        fit_camera();  // 相机自动取景
#ifdef PMX_ENABLE_PHYSICS
        if (!physics.build(model)) status = "物理构建失败：" + physics.error;
        physics_enabled = false;
        physics.enabled = false;
#endif
        status = "已加载 " + path;
        return true;
    } catch (const std::bad_alloc&) {
        // 贴图解码/上传阶段的内存不足不能冒到主循环：未捕获异常会直接
        // terminate（用户看到的就是「导入时闪退」），这里转成界面错误。
        renderer.release_model();
        if (err) *err = "加载失败：内存不足（模型或贴图过大）";
        return false;
    } catch (const std::exception& e) {
        renderer.release_model();
        if (err) *err = std::string("加载失败：") + e.what();
        return false;
    } catch (...) {
        renderer.release_model();
        if (err) *err = "加载失败：未知错误";
        return false;
    }
}

void Viewer::apply_morphs() {
    const std::unordered_map<int, float> resolved =
        pmx::resolve_morph_weights(model, morph_weights);
    pmx::MorphWeights weights(resolved.begin(), resolved.end());
    // 附件也参与形态后的基底同步：主模型的顶点形态不影响追加的附件段，
    // 但 update_base 需要与渲染模型一致的顶点数量。
    const pmx::Model& am = active_model();
    pmx::VertexMorphResult vm = pmx::apply_vertex_morphs(am, weights);
    renderer.update_base(am, vm);
    if (pose) pose->apply(&weights);
    morph_dirty = false;
    // 骨骼形态可能改了 IK 链上的骨骼，下一帧需要重解一次。
    if (preview_mode) ik_dirty = true;
}

pmx::RenderSettings Viewer::flesh_render_settings() const {
    pmx::RenderSettings s;
    s.flesh = kFleshEnabled && flesh;
    s.flesh_gpu = flesh_gpu;
    s.flesh_range = flesh_range;
    s.flesh_dent = flesh_dent;
    s.flesh_bulge = flesh_bulge;
    s.flesh_width = flesh_width;
    s.flesh_firmness = flesh_firmness;
    s.flesh_region_bone = flesh_region_bone;
    s.flesh_region_firmness = flesh_region_firmness;
    s.flesh_taper = flesh_taper;
    s.flesh_taper_reach = flesh_taper_reach;
    s.flesh_taper_falloff = flesh_taper_falloff;
    s.flesh_colliders = flesh_colliders;
    s.show_flesh_colliders = flesh_colliders_visible;
    s.flesh_cache = flesh_cache;
    s.flesh_smooth = flesh_smooth;
    s.flesh_frame = preview_mode ? motion_frame : -1.0f;
    s.use_gpu_skinning = false;
    return s;
}

bool Viewer::bake_flesh_frame(int frame, std::string* err) {
    if (!pose) {
        if (err) *err = "没有可用的姿态";
        return false;
    }
    if (!preview_mode) {
        if (err) *err = "只能在预览模式下烘焙动作";
        return false;
    }
    motion_frame = static_cast<float>(frame);
    apply_motion_frame();
    if (morph_dirty) apply_morphs();
    pose->apply(&morph_weights);
    pose->solve_ik();
    pose->world();
    const pmx::RenderSettings fs = flesh_render_settings();
    if (!renderer.bake_flesh_frame(active_model(), *pose, fs, frame, err)) return false;
    return true;
}

void Viewer::reset_physics() {
#ifdef PMX_ENABLE_PHYSICS
    accessory_reset = true;  // 附件物理跟着重置，重新摆到当前姿态
    if (!physics_ptr) return;
    physics.gravity = gravity;
    physics.iterations = iterations;
    physics.ground = ground;
    physics.set_params(gravity, iterations);
    physics.enabled = physics_enabled;
    if (physics_enabled && pose) {
        apply_morphs();
        physics.reset(*pose, &morph_weights, true);
    }
#endif
}

void Viewer::settle_physics() {
#ifdef PMX_ENABLE_PHYSICS
    if (!physics_ptr || !physics_enabled) return;
    physics.clear_velocities();
    if (accessory_physics) accessory_physics->clear_velocities();
#endif
}

pmx::Selection Viewer::pick_at(float sx, float sy, int fb_w, int fb_h, int kinds) {
    if (!pose) return pmx::Selection{};
    // 已隐藏的叠加层不参与拾取，否则不可见的刚体/关节会抢走骨骼的双击。
    if (!show_bones) kinds &= ~pmx::PICK_BONE;
    if (!show_rigid) kinds &= ~pmx::PICK_RIGID;
    if (!show_joints) kinds &= ~pmx::PICK_JOINT;
    if (kinds == 0) return pmx::Selection{};
    const std::vector<std::uint8_t>* mask = bone_visible.empty() ? nullptr : &bone_visible;
    return renderer.pick(model, *pose, physics_ptr, camera.view(),
                         camera.projection(static_cast<float>(fb_w) /
                                           static_cast<float>(std::max(1, fb_h))),
                         fb_w, fb_h, sx, sy, 12.0f, kinds, mask);
}

std::vector<pmx::Selection> Viewer::pick_candidates_at(float sx, float sy, int fb_w, int fb_h,
                                                       int kinds) {
    if (!pose) return {};
    if (!show_bones) kinds &= ~pmx::PICK_BONE;
    if (!show_rigid) kinds &= ~pmx::PICK_RIGID;
    if (!show_joints) kinds &= ~pmx::PICK_JOINT;
    if (kinds == 0) return {};
    const std::vector<std::uint8_t>* mask = bone_visible.empty() ? nullptr : &bone_visible;
    return renderer.pick_candidates(
        model, *pose, physics_ptr, camera.view(),
        camera.projection(static_cast<float>(fb_w) / static_cast<float>(std::max(1, fb_h))), fb_w,
        fb_h, sx, sy, 12.0f, kinds, mask);
}

void Viewer::apply_pick(const pmx::Selection& hit) {
    if (hit.kind == pmx::Selection::NONE) {
        if (sel.kind != SelKind::None) {
            select(SelKind::None, -1);
            status = "取消选择";
        }
        reveal_selection = false;
        reveal_frames = 0;
        focus_overlay = false;
        return;
    }
    if (hit.kind == pmx::Selection::BONE) {
        select(SelKind::Bone, hit.index);
        // 预览模式的骨骼列表在独立「检索」窗口里；选中骨骼只做视口高亮，
        // 不自动弹出该窗口（需要时用 Ctrl+F 或「视图 → 检索…」打开）。
        if (preview_mode) {
            reveal_tab = nullptr;
        } else {
            reveal_tab = "骨骼";
        }
        status = preview_mode
                     ? "已选中「" + bone_name(hit.index) + "」：左键拖动位移 · 右键拖动旋转"
                     : "已选中「" + bone_name(hit.index) + "」：摆姿请切到预览模式（Ctrl+M）";
    } else if (hit.kind == pmx::Selection::RIGID) {
        select(SelKind::Rigid, hit.index);
        reveal_tab = "物理";
        const pmx::RigidBody& rb = model.rigid[static_cast<std::size_t>(hit.index)];
        status = "已选中刚体「" +
                 pmx::name_with_zh(pmx::NameKind::Rigid, rb.name, rb.name_en) + "」";
    } else {
        select(SelKind::Joint, hit.index);
        reveal_tab = "物理";
        const pmx::Joint& jt = model.joints[static_cast<std::size_t>(hit.index)];
        status = "已选中关节「" +
                 pmx::name_with_zh(pmx::NameKind::Joint, jt.name, jt.name_en) + "」";
    }
    // 切面板要等下一帧生效，保持两帧让 SetSelected 与滚动都落地。
    reveal_frames = 2;
    reveal_selection = true;
    // 骨骼/刚体/关节被整体隐藏时，这一项临时显示并高亮，取消选择后恢复。
    focus_overlay = true;
}

void Viewer::draw_pick_choices() {
    if (pick_choices.empty()) return;

    auto label_of = [this](const pmx::Selection& c) {
        if (c.kind == pmx::Selection::BONE) {
            const std::string name = bone_name(c.index);
            return "骨骼  " + (name.empty() ? "#" + std::to_string(c.index) : name);
        }
        if (c.kind == pmx::Selection::RIGID) {
            const pmx::RigidBody& rb = model.rigid[static_cast<std::size_t>(c.index)];
            const std::string name =
                pmx::name_with_zh(pmx::NameKind::Rigid, rb.name, rb.name_en);
            return "刚体  " + (name.empty() ? "#" + std::to_string(c.index) : name);
        }
        const pmx::Joint& jt = model.joints[static_cast<std::size_t>(c.index)];
        const std::string name =
            pmx::name_with_zh(pmx::NameKind::Joint, jt.name, jt.name_en);
        return "关节  " + (name.empty() ? "#" + std::to_string(c.index) : name);
    };

    // 真正的 ImGui Popup：点外部自动关闭，也不会被工作区其它窗口抢走点击。
    if (pick_choice_frame == ImGui::GetFrameCount()) ImGui::OpenPopup("###pmx_pick_choices");
    ImGui::SetNextWindowPos(ImVec2(pick_choice_pos[0] + 8.0f, pick_choice_pos[1] + 8.0f),
                            ImGuiCond_Always);
    ImGui::SetNextWindowBgAlpha(0.96f);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(pmxui::scale(8.0f),
                                                            pmxui::scale(6.0f)));
    if (ImGui::BeginPopup("###pmx_pick_choices")) {
        ImGui::TextDisabled("选择对象（%d 个重叠）", static_cast<int>(pick_choices.size()));
        ImGui::Separator();
        int chosen = -1;
        for (std::size_t i = 0; i < pick_choices.size(); ++i) {
            // 名称可能重复，追加编号保证控件 ID 唯一。
            const std::string label = label_of(pick_choices[i]) + "##" + std::to_string(i);
            if (ImGui::Selectable(label.c_str())) chosen = static_cast<int>(i);
        }
        ImGui::Separator();
        ImGui::TextDisabled("Esc 或点击空白处取消");
        if (chosen >= 0) {
            apply_pick(pick_choices[static_cast<std::size_t>(chosen)]);
            pick_choices.clear();
            ImGui::CloseCurrentPopup();
        } else if (ImGui::IsKeyPressed(ImGuiKey_Escape, false)) {
            pick_choices.clear();
            ImGui::CloseCurrentPopup();
        }
        ImGui::EndPopup();
    } else if (pick_choice_frame != ImGui::GetFrameCount()) {
        pick_choices.clear();  // 点击外部时 popup 已自动关闭
    }
    ImGui::PopStyleVar();
}

const char* Viewer::bone_drag_block(int index, bool move) const {
    if (index < 0 || index >= static_cast<int>(model.bones.size())) return "不可操作";
    const std::uint16_t flags = model.bones[static_cast<std::size_t>(index)].flags;
    if (!(flags & pmx::BF_ENABLED)) return "不可操作";
    if (move && !(flags & pmx::BF_TRANSLATABLE)) return "不可移动";
    if (!move && !(flags & pmx::BF_ROTATABLE)) return "不可旋转";
    return "";
}

std::string Viewer::bone_name(int index) const {
    if (index < 0 || index >= static_cast<int>(model.bones.size())) return std::string();
    const pmx::Bone& bone = model.bones[static_cast<std::size_t>(index)];
    return pmx::name_with_zh(pmx::NameKind::Bone, bone.name, bone.name_en);
}

void Viewer::fit_camera() {
    if (model.vertices.pos.empty()) return;
    pmx::Vec3 lo = model.vertices.pos[0], hi = lo;
    auto include = [&lo, &hi](const pmx::Vec3& p) {
        lo.x = std::min(lo.x, p.x); lo.y = std::min(lo.y, p.y); lo.z = std::min(lo.z, p.z);
        hi.x = std::max(hi.x, p.x); hi.y = std::max(hi.y, p.y); hi.z = std::max(hi.z, p.z);
    };
    for (const pmx::Vec3& p : model.vertices.pos) include(p);
    // 多模型场景：取景要覆盖所有可见的场景模型，而不是只框住主模型。
    for (const SceneModel& sm : scene_models) {
        if (!sm.visible) continue;
        for (const pmx::Vec3& p : sm.model.vertices.pos) include(p);
    }
    camera.fit(lo, hi);
}

Viewer::PoseEntry Viewer::capture_pose() const {
    PoseEntry e;
    if (!pose) return e;
    e.base_rot = pose->base_rot;
    e.base_trans = pose->base_trans;
    e.ov_rot = pose->ov_rot;
    e.ov_trans = pose->ov_trans;
    e.ik_enabled = pose->ik_enabled;
    e.weights = morph_weights;
    e.values = morph_values;
    return e;
}

void Viewer::reset_pose() {
    if (!pose) return;
    push_pose_undo("重置姿态");
    clear_manual_pose();
    pose->reset();
    pose->solve_ik();
    pose->world();
    ik_dirty = false;
    status = "已重置姿态";
}

bool Viewer::save_model(const std::string& path, std::string* err) {
    try {
        pmx::save_pmx(model, path);
        model_path = path;
        clear_dirty();
        status = "已保存 " + path;
        return true;
    } catch (const std::exception& e) {
        if (err) *err = e.what();
        return false;
    }
}

void Viewer::handle_shortcuts() {
    ImGuiIO& io = ImGui::GetIO();
    if (io.WantTextInput) return;
    // 退出确认框是模态的：弹窗期间不响应其它快捷键（Esc 由弹窗自己处理）。
    if (close_requested) return;
    if (io.KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_M, false)) set_preview_mode(!preview_mode);
    // Ctrl+, 打开设置窗口（与「帮助 → 设置与快捷键…」一致）。
    if (io.KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_Comma, false)) show_settings_window = true;
    // Ctrl+F：预览模式打开「检索」工具窗口，方便快速定位骨骼。
    if (io.KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_F, false)) {
        if (preview_mode) {
            show_search_window = true;
            focus_preview_search = true;
            reveal_selection = false;
        } else {
            status = "编辑模式请用「骨骼」页的搜索框；快速检索并摆姿请切到预览模式（Ctrl+M）";
        }
    }
    if (ImGui::IsKeyPressed(ImGuiKey_F, false) && !io.KeyCtrl) fit_camera();
    if (ImGui::IsKeyPressed(ImGuiKey_R, false) && !io.KeyCtrl) reset_pose();
    // Ctrl+T：展开 / 收起底部时间线；K：把当前姿态打成关键帧。
    if (pmx::modules().timeline && io.KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_T, false)) {
        if (!preview_mode) {
            status = "时间线只在预览模式使用（Ctrl+M）";
        } else {
            timeline.enabled = !timeline.enabled;
            if (timeline.enabled && !timeline.clip && motion) timeline_sync_from_motion(*this);
        }
    }
    if (pmx::modules().timeline && preview_mode && !io.KeyCtrl &&
        ImGui::IsKeyPressed(ImGuiKey_K, false)) {
        // 相机动作独立于时间线面板：相机视角下随时可以打帧。
        if (camera_view) {
            timeline_insert_camera_key(*this);
        } else if (timeline.enabled) {
            timeline_insert_key(*this);
        }
    }
    // 0 / 小键盘 0：进入 / 退出相机视角（Blender 的 Numpad 0 习惯）。
    if (!io.KeyCtrl && !io.KeyShift && !io.KeyAlt &&
        (ImGui::IsKeyPressed(ImGuiKey_0, false) ||
         ImGui::IsKeyPressed(ImGuiKey_Keypad0, false)))
        toggle_camera_view();
    if (ImGui::IsKeyPressed(ImGuiKey_P, false) && !io.KeyCtrl) {
        physics_enabled = !physics_enabled;
        reset_physics();
    }
    // 撤销 / 重做两种模式都可用：预览模式只允许撤销姿态条目，数据快照会被 undo() 拦下。
    if (io.KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_Z, false)) {
        if (io.KeyShift) redo();
        else undo();
    }
    if (io.KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_Y, false)) redo();
    // 预览模式模型只读：保存不可用（载入模型仍然允许）。
    if (!preview_mode) {
        const bool ctrl_s = io.KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_S, false);
        // Ctrl+S 覆盖保存，Ctrl+Shift+S 另存为；与菜单保存走同一入口。
        if (ctrl_s) save_model_dialog(io.KeyShift);
    } else if (io.KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_S, false)) {
        // 预览模式下 Ctrl+S 保存动作（时间线关键帧 / 导入的 VMD）。
        save_motion_dialog();
    }
    if (io.KeyCtrl && ImGui::IsKeyPressed(ImGuiKey_O, false)) {
        const std::string path = pick_open_file(kPmxFilter, L"打开 PMX 模型");
        if (!path.empty()) {
            std::string err;
            if (load_model(path, &err)) error.clear();
            else error = err;
        }
    }
}

void Viewer::handle_input(GLFWwindow* window, int fb_w, int fb_h) {
    ImGuiIO& io = ImGui::GetIO();
    (void)window;
    if (io.WantCaptureMouse) {
        drag_mode = DRAG_NONE;
        drag_bone = -1;
        return;
    }
    const float scale_x = fb_w > 0 ? static_cast<float>(fb_w) / std::max(1.0f, io.DisplaySize.x) : 1.0f;
    const float scale_y = fb_h > 0 ? static_cast<float>(fb_h) / std::max(1.0f, io.DisplaySize.y) : 1.0f;
    const float mx = io.MousePos.x * scale_x;
    const float my = io.MousePos.y * scale_y;

    // 双击帧同时会触发 IsMouseClicked：先判双击，避免多压一条空撤销记录。
    const bool double_click = ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left);

    // PmxEditor 把「改数据」与「试姿态」分开：预览模式相当于 TransformView（负责摆姿），
    // 编辑模式相当于 PmxView（只改数据，不做临时变换）。因此拖动骨骼只在预览模式生效。
    const bool can_pose = preview_mode;

    // ---- 按下：已选中的骨骼才可拖动，否则只操作视角
    if (ImGui::IsMouseClicked(ImGuiMouseButton_Left) && !double_click) {
        const pmx::Selection hit = pick_at(mx, my, fb_w, fb_h, pmx::PICK_BONE);
        if (can_pose && hit.kind == pmx::Selection::BONE &&
            selection.kind == pmx::Selection::BONE && selection.index == hit.index && pose &&
            !bone_drag_block(hit.index, true)[0]) {
            drag_mode = DRAG_MOVE;  // 左键位移（含 IK 控制器）
            drag_bone = hit.index;
            drag_moved = false;     // 撤销记录 / 取消动作都推迟到真正产生位移
        } else {
            if (hit.kind == pmx::Selection::BONE && !can_pose)
                status = "编辑模式只改数据；摆骨骼请切到预览模式（Ctrl+M）";
            else if (hit.kind == pmx::Selection::BONE &&
                     !(selection.kind == pmx::Selection::BONE &&
                       selection.index == hit.index))
                status = "「" + bone_name(hit.index) + "」未选中：双击选中后才能位移 / 旋转";
            drag_mode = DRAG_ORBIT;
        }
    }
    if (ImGui::IsMouseClicked(ImGuiMouseButton_Right)) {
        const pmx::Selection hit = pick_at(mx, my, fb_w, fb_h, pmx::PICK_BONE);
        if (can_pose && hit.kind == pmx::Selection::BONE &&
            selection.kind == pmx::Selection::BONE && selection.index == hit.index && pose &&
            !bone_drag_block(hit.index, false)[0]) {
            drag_mode = DRAG_ROTATE;  // 右键旋转
            drag_bone = hit.index;
            drag_moved = false;
        } else {
            if (hit.kind == pmx::Selection::BONE && !can_pose)
                status = "编辑模式只改数据；摆骨骼请切到预览模式（Ctrl+M）";
            else if (hit.kind == pmx::Selection::BONE &&
                     !(selection.kind == pmx::Selection::BONE &&
                       selection.index == hit.index))
                status = "「" + bone_name(hit.index) + "」未选中：双击选中后才能位移 / 旋转";
            drag_mode = DRAG_PAN;
        }
    }
    if (ImGui::IsMouseClicked(ImGuiMouseButton_Middle))
        drag_mode = io.KeyShift ? DRAG_PAN : DRAG_ORBIT;

    // ---- 双击选中：落点有多个可选中对象时，在鼠标旁弹候选框由用户指定。
    if (double_click) {
        drag_mode = DRAG_NONE;
        drag_bone = -1;
        const std::vector<pmx::Selection> hits =
            pick_candidates_at(mx, my, fb_w, fb_h, pmx::PICK_ALL);
        pick_choices.clear();
        if (hits.size() > 1) {
            pick_choices = hits;
            pick_choice_pos[0] = io.MousePos.x;
            pick_choice_pos[1] = io.MousePos.y;
            pick_choice_frame = ImGui::GetFrameCount();
            status = "落点有 " + std::to_string(hits.size()) + " 个可选中对象：请在候选框中选择";
        } else {
            apply_pick(hits.empty() ? pmx::Selection{} : hits.front());
        }
    }

    // ---- 拖动
    const float dx = io.MouseDelta.x * scale_x;
    const float dy = io.MouseDelta.y * scale_y;
    switch (drag_mode) {
        case DRAG_ORBIT:
            if (ImGui::IsMouseDown(ImGuiMouseButton_Left) ||
                ImGui::IsMouseDown(ImGuiMouseButton_Middle))
                camera.orbit(dx, dy);
            break;
        case DRAG_PAN:
            if (ImGui::IsMouseDown(ImGuiMouseButton_Right) ||
                ImGui::IsMouseDown(ImGuiMouseButton_Middle))
                camera.pan(dx, dy);
            break;
        case DRAG_MOVE:
            if (pose && drag_bone >= 0 && (dx != 0.0f || dy != 0.0f)) {
                if (!drag_moved) {
                    drag_moved = true;
                    push_pose_undo("移动骨骼", "drag_bone");
                    remember_manual_pose(drag_bone);  // 真正拖动才取消这根骨骼的动作
                    const pmx::Bone& owner = model.bones[static_cast<std::size_t>(drag_bone)];
                    if ((owner.flags & pmx::BF_IK) && owner.ik) {
                        manual_ik_mutes.erase(drag_bone);
                        pose->set_ik_enabled(drag_bone, true);
                    }
                }
                const float k = camera.distance * 0.0016f;
                const pmx::Vec3 delta = camera.right() * (dx * k) - camera.up_vec() * (dy * k);
                pose->translate_world(drag_bone, delta);
                remember_manual_pose(drag_bone);
                pose->solve_ik();
                pose->world();
            }
            break;
        case DRAG_ROTATE:
            if (pose && drag_bone >= 0 && (dx != 0.0f || dy != 0.0f)) {
                if (!drag_moved) {
                    drag_moved = true;
                    push_pose_undo("旋转骨骼", "drag_bone");
                    remember_manual_pose(drag_bone);  // 真正拖动才取消这根骨骼的动作
                    // 旋转只改末端朝向：关闭会被这次旋转牵动的 IK 链，避免原点被 IK 拉走。
                    mute_conflicting_ik(drag_bone);
                }
                // 视图是左手系镜像，屏幕拖动方向对应的世界旋转取反，
                // 保持原来的「抓住骨骼拖动」手感。
                pose->rotate_world(drag_bone, pmx::Vec3{0.0f, 1.0f, 0.0f}, -dx * 0.012f);
                pose->rotate_world(drag_bone, camera.right(), -dy * 0.012f);
                remember_manual_pose(drag_bone);
                pose->solve_ik();
                pose->world();
            }
            break;
        default:
            break;
    }
    if (ImGui::IsMouseReleased(ImGuiMouseButton_Left) ||
        ImGui::IsMouseReleased(ImGuiMouseButton_Right) ||
        ImGui::IsMouseReleased(ImGuiMouseButton_Middle)) {
        if ((drag_mode == DRAG_MOVE || drag_mode == DRAG_ROTATE) && pose) {
            // 松手时用完整迭代再收敛一次，保证姿态精确。
            pose->solve_ik();
            pose->world();
            status = "姿态已更新";
            // 自动关键：拖完骨骼立刻把当前姿态写进时间线（与 MMD 的自动打帧一致）。
            if (drag_moved && preview_mode && timeline.auto_key && timeline.clip &&
                pmx::modules().timeline && timeline.enabled)
                timeline_insert_key(*this);
        }
        drag_mode = DRAG_NONE;
        drag_bone = -1;
    }

    if (io.MouseWheel != 0.0f) camera.zoom(io.MouseWheel);
}

void Viewer::draw_ui() {
    static bool vpd_include_all = false;

    auto open_pmx = [this]() {
        const std::string path = pick_open_file(kPmxFilter, L"打开 PMX 模型");
        if (path.empty()) return;
        std::string err;
        if (load_model(path, &err)) error.clear();
        else error = err;
    };
    auto import_vpd = [this]() {
        if (!pose) {
            error = "尚未加载模型";
            return;
        }
        const std::string path = pick_open_file(kVpdFilter, L"导入 VPD 姿态");
        if (path.empty()) return;
        std::string err;
        if (apply_vpd_file(path, &err)) error.clear();
        else error = err;
    };
    auto import_vmd = [this]() {
        if (!pose) {
            error = "尚未加载模型";
            return;
        }
        const std::vector<std::string> paths =
            pick_open_files(kVmdFilter, L"导入 VMD（动作 / 相机，可多选叠加）");
        if (paths.empty()) return;
        std::string err;
        if (load_vmd_files(paths, &err, true)) error.clear();
        else error = err;
    };
    auto save = [this]() { save_model_dialog(false); };
    auto save_as = [this]() { save_model_dialog(true); };
    auto export_vpd = [this]() {
        if (!pose) return;
        std::string default_path = model_path;
        if (!default_path.empty()) {
            const std::size_t dot = default_path.find_last_of('.');
            const std::size_t slash = default_path.find_last_of("/\\");
            if (dot != std::string::npos && (slash == std::string::npos || dot > slash))
                default_path = default_path.substr(0, dot);
            default_path += ".vpd";
        }
        const std::string out = pick_save_file(kVpdFilter, L"导出 VPD 姿态", default_path, L"vpd");
        if (out.empty()) return;
        try {
            const pmx::VpdExport res =
                pmx::save_vpd(out, model, *pose, &morph_weights, "", vpd_include_all);
            status = "已导出 VPD " + res.path + "（" + std::to_string(res.bones) +
                     " 骨骼 / " + std::to_string(res.morphs) + " 形态，" +
                     res.encoding + "）";
            error.clear();
        } catch (const std::exception& e) {
            error = e.what();
        }
    };

    auto export_vmd = [this]() {
        if (!pose) return;
        std::string default_path = model_path;
        if (!default_path.empty()) {
            const std::size_t dot = default_path.find_last_of('.');
            const std::size_t slash = default_path.find_last_of("/\\");
            if (dot != std::string::npos && (slash == std::string::npos || dot > slash))
                default_path = default_path.substr(0, dot);
            default_path += ".vmd";
        }
        const std::string out =
            pick_save_file(kVmdFilter, L"导出 VMD 动作", default_path, L"vmd");
        if (out.empty()) return;
        try {
            const int frame = static_cast<int>(std::lround(motion_frame));
            const pmx::VmdExport res = pmx::save_vmd(out, model, *pose, &morph_weights, "",
                                                     vpd_include_all, frame);
            status = "已导出 VMD " + res.path + "（" + std::to_string(res.bones) + " 骨骼 / " +
                     std::to_string(res.morphs) + " 形态，第 " + std::to_string(res.frame) +
                     " 帧）";
            error.clear();
        } catch (const std::exception& e) {
            error = e.what();
        }
    };

    const ImGuiViewport* viewport = ImGui::GetMainViewport();
    const float margin = pmxui::scale(8.0f);
    const float menu_h = ImGui::GetFrameHeight();
    const float status_h = ImGui::GetFrameHeight() + pmxui::scale(4.0f);

    // 相机视角的取景框：按输出宽高比压暗画面外区域（Blender 的 passepartout）。
    if (camera_view) {
        ImDrawList* dl = ImGui::GetBackgroundDrawList();
        const float area_left = viewport->Pos.x;
        const float area_right = viewport->Pos.x + viewport->Size.x;
        const float area_top = viewport->Pos.y + menu_h;
        const float area_bottom = viewport->Pos.y + viewport->Size.y - status_h;
        const float aspect =
            output.height > 0 ? static_cast<float>(output.width) /
                                    static_cast<float>(output.height)
                              : 16.0f / 9.0f;
        float frame_w = area_right - area_left;
        float frame_h = frame_w / std::max(aspect, 0.05f);
        if (frame_h > area_bottom - area_top) {
            frame_h = area_bottom - area_top;
            frame_w = frame_h * aspect;
        }
        const ImVec2 lo{(area_left + area_right - frame_w) * 0.5f,
                        (area_top + area_bottom - frame_h) * 0.5f};
        const ImVec2 hi{lo.x + frame_w, lo.y + frame_h};
        const ImU32 mask = ImGui::GetColorU32(ImVec4(0.0f, 0.0f, 0.0f, 0.62f));
        dl->AddRectFilled(ImVec2(area_left, area_top), ImVec2(area_right, lo.y), mask);
        dl->AddRectFilled(ImVec2(area_left, hi.y), ImVec2(area_right, area_bottom), mask);
        dl->AddRectFilled(ImVec2(area_left, lo.y), ImVec2(lo.x, hi.y), mask);
        dl->AddRectFilled(ImVec2(hi.x, lo.y), ImVec2(area_right, hi.y), mask);
        dl->AddRect(lo, hi, ImGui::GetColorU32(ImVec4(0.98f, 0.78f, 0.42f, 0.95f)), 0.0f, 0,
                    2.0f);
        // 四角加粗的取景标记。
        const float tick = std::min(frame_w, frame_h) * 0.06f;
        const ImU32 corner = ImGui::GetColorU32(ImVec4(1.0f, 0.9f, 0.6f, 1.0f));
        dl->AddLine(lo, ImVec2(lo.x + tick, lo.y), corner, 3.0f);
        dl->AddLine(lo, ImVec2(lo.x, lo.y + tick), corner, 3.0f);
        dl->AddLine(ImVec2(hi.x, lo.y), ImVec2(hi.x - tick, lo.y), corner, 3.0f);
        dl->AddLine(ImVec2(hi.x, lo.y), ImVec2(hi.x, lo.y + tick), corner, 3.0f);
        dl->AddLine(ImVec2(lo.x, hi.y), ImVec2(lo.x + tick, hi.y), corner, 3.0f);
        dl->AddLine(ImVec2(lo.x, hi.y), ImVec2(lo.x, hi.y - tick), corner, 3.0f);
        dl->AddLine(hi, ImVec2(hi.x - tick, hi.y), corner, 3.0f);
        dl->AddLine(hi, ImVec2(hi.x, hi.y - tick), corner, 3.0f);
    }

    // ------------------------------------------------------------ 顶部菜单栏
    if (ImGui::BeginMainMenuBar()) {
        // 模式切换：编辑（可改模型）/ 预览（模型只读，只保留视角、物理、动作、形态）。
        {
            const ImVec4 acc = pmxtheme::accent();
            auto mode_button = [&](const char* label, bool active) {
                if (active) {
                    ImGui::PushStyleColor(ImGuiCol_Button, acc);
                    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, acc);
                    ImGui::PushStyleColor(ImGuiCol_ButtonActive, acc);
                    ImGui::PushStyleColor(ImGuiCol_Text, pmxtheme::accent_text());
                } else {
                    ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0, 0, 0, 0));
                }
                const bool pressed = ImGui::SmallButton(label);
                if (active) {
                    ImGui::PopStyleColor(4);
                } else {
                    ImGui::PopStyleColor(1);
                }
                return pressed;
            };
            if (mode_button("编辑", !preview_mode)) set_preview_mode(false);
            if (mode_button("预览", preview_mode)) set_preview_mode(true);
        }
        if (ImGui::BeginMenu("文件")) {
            // 菜单栏不再单列「编辑」，避免与顶部「编辑 / 预览」模式按钮重名歧义；
            // 撤销 / 重做并入「文件」，检索归入「视图」，设置归入「帮助」。
            ImGui::BeginDisabled(!can_undo());
            if (ImGui::MenuItem("撤销", "Ctrl+Z")) undo();
            ImGui::EndDisabled();
            ImGui::BeginDisabled(!can_redo());
            if (ImGui::MenuItem("重做", "Ctrl+Y")) redo();
            ImGui::EndDisabled();
            ImGui::Separator();
            if (ImGui::MenuItem("打开 PMX…", "Ctrl+O")) open_pmx();
            const bool has_model = pose != nullptr;
            if (ImGui::MenuItem("场景模型…", nullptr, show_scene_window, has_model))
                show_scene_window = !show_scene_window;
            if (ImGui::MenuItem("导入附件模型…", nullptr, false, has_model)) {
                const std::string path = pick_open_file(kPmxFilter, L"导入附件 PMX");
                if (!path.empty()) {
                    std::string err;
                    if (load_accessory(path, &err)) error.clear();
                    else error = err;
                }
            }
            if (ImGui::MenuItem("移除附件", nullptr, false, has_model && accessory_loaded))
                clear_accessory();
            // 姿态与动作属于预览模式（PmxEditor 的 TransformView），编辑模式不叠加。
            const bool can_pose_file = pose != nullptr && preview_mode;
            if (ImGui::MenuItem("导入 VPD…", nullptr, false, can_pose_file)) import_vpd();
            if (ImGui::MenuItem("导入 VMD…", nullptr, false, can_pose_file)) import_vmd();
            ImGui::Separator();
            const bool can_edit = pose != nullptr && !preview_mode;
            if (ImGui::MenuItem("保存", "Ctrl+S", false, can_edit)) save();
            if (ImGui::MenuItem("另存为…", "Ctrl+Shift+S", false, can_edit)) save_as();
            if (ImGui::MenuItem("保存动作 (VMD)…", "Ctrl+S", false, can_pose_file))
                save_motion_dialog();
            ImGui::Separator();
            if (ImGui::MenuItem("导出 VPD…", nullptr, false, can_edit)) export_vpd();
            if (ImGui::MenuItem("导出 VMD…", nullptr, false, can_edit)) export_vmd();
            ImGui::MenuItem("导出全部骨骼", nullptr, &vpd_include_all, can_edit);
            ImGui::Separator();
            if (pmx::modules().bake &&
                ImGui::MenuItem("烘焙动作…", nullptr, show_bake_window, has_model))
                show_bake_window = !show_bake_window;
            if ((pmx::modules().render_output || pmx::modules().audio) &&
                ImGui::MenuItem("渲染输出…", nullptr, show_output_window, has_model))
                show_output_window = !show_output_window;
            ImGui::Separator();
            if (ImGui::MenuItem("退出", "Alt+F4")) {
                // 有未保存修改时先弹确认框，由 draw_close_confirm 决定是否真的退出。
                if (dirty || motion_dirty_edit || camera_motion.dirty) {
                    close_requested = true;
                } else if (GLFWwindow* current = glfwGetCurrentContext()) {
                    glfwSetWindowShouldClose(current, 1);
                }
            }
            ImGui::EndMenu();
        }
        if (ImGui::BeginMenu("视图")) {
            if (ImGui::MenuItem("预览模式", "Ctrl+M", preview_mode))
                set_preview_mode(!preview_mode);
            ImGui::Separator();
            ImGui::MenuItem("模型网格", nullptr, &show_mesh);
            if (ImGui::BeginMenu("骨骼")) {
                ImGui::MenuItem("显示骨骼", nullptr, &show_bones);
                ImGui::Separator();
                ImGui::TextDisabled("按分类显示");
                for (int c = 0; c < pmx::kBoneCategoryCount; ++c) {
                    bool on = bone_category_visible[static_cast<std::size_t>(c)];
                    ImGui::PushID(c);
                    // 用复选框而不是 MenuItem：点一次菜单不会自动关闭，可以连续开关多个分类。
                    if (ImGui::Checkbox(pmx::bone_category_name(static_cast<pmx::BoneCategory>(c)),
                                        &on))
                        set_bone_category_visible(c, on);
                    ImGui::PopID();
                }
                ImGui::EndMenu();
            }
            ImGui::MenuItem("刚体", nullptr, &show_rigid);
            ImGui::MenuItem("关节", nullptr, &show_joints);
            ImGui::MenuItem("地面网格", nullptr, &grid);
            ImGui::MenuItem("光源指示", nullptr, &show_light);
            ImGui::SetItemTooltip("在视口画出方向光的太阳标记与照射方向");
            ImGui::Separator();
            ImGui::MenuItem("线框", nullptr, &wireframe);
            ImGui::MenuItem("描边", nullptr, &outline);
            ImGui::MenuItem("忽略材质透明度（PmxEditor 预览）", nullptr, &preview_alpha);
            ImGui::MenuItem("GPU 蒙皮", nullptr, &use_gpu);
            bool flat_toon = toon > 0.5f;
            if (ImGui::MenuItem("卡通光照", nullptr, &flat_toon))
                toon = flat_toon ? 1.0f : 0.0f;
            ImGui::Separator();
            if (ImGui::MenuItem("检索…", "Ctrl+F", show_search_window,
                                preview_mode && pose != nullptr)) {
                show_search_window = !show_search_window;
                if (show_search_window) {
                    focus_preview_search = true;
                    reveal_selection = false;
                }
            }
            if (ImGui::MenuItem("相机…", nullptr, show_camera_window, pose != nullptr))
                show_camera_window = !show_camera_window;
            if (ImGui::MenuItem("灯光…", nullptr, show_light_window))
                show_light_window = !show_light_window;
            if (kFleshEnabled && ImGui::MenuItem("肉体…", nullptr, show_flesh_window))
                show_flesh_window = !show_flesh_window;
            ImGui::Separator();
            if (ImGui::MenuItem("重置姿态", "R")) reset_pose();
            if (ImGui::MenuItem("相机居中", "F")) fit_camera();
            if (ImGui::MenuItem("物理演算", "P", physics_enabled)) {
                physics_enabled = !physics_enabled;
                reset_physics();
            }
            ImGui::Separator();
            if (ImGui::BeginMenu("主题")) {
                const bool light = theme == "light";
                if (ImGui::MenuItem("深色", nullptr, !light) && light) {
                    theme = "dark";
                    pmxtheme::apply_theme(theme);
                    pmxtheme::apply_scene_theme(*this);
                    pmxtheme::save_settings(*this);
                }
                if (ImGui::MenuItem("亮色", nullptr, light) && !light) {
                    theme = "light";
                    pmxtheme::apply_theme(theme);
                    pmxtheme::apply_scene_theme(*this);
                    pmxtheme::save_settings(*this);
                }
                ImGui::EndMenu();
            }
            ImGui::EndMenu();
        }
        if (ImGui::BeginMenu("帮助")) {
            if (ImGui::MenuItem("设置与快捷键…")) show_settings_window = true;
            ImGui::Separator();
            ImGui::TextDisabled("PmxStudio " PMXSTUDIO_VERSION " · GPLv3");
            ImGui::EndMenu();
        }
        ImGui::EndMainMenuBar();
    }

    // ------------------------------------------------------------ 底部状态栏
    char stats[256];
    char scene_info[32] = "";
    if (!scene_models.empty())
        std::snprintf(scene_info, sizeof scene_info, " · 场景 %zu",
                      scene_models.size());
    std::snprintf(stats, sizeof stats,
                  "FPS %.1f · 顶点 %zu · 三角面 %zu · 骨骼 %zu · 刚体 %zu · 关节 %zu · 视距 %.1f%s",
                  fps, model.vertices.size(), model.n_faces(), model.bones.size(),
                  model.rigid.size(), model.joints.size(), camera.distance, scene_info);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding, 0.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding,
                        ImVec2(pmxui::scale(10.0f), pmxui::scale(3.0f)));
    ImGui::PushStyleColor(ImGuiCol_WindowBg, ImGui::GetStyleColorVec4(ImGuiCol_TitleBg));
    ImGui::SetNextWindowPos(
        ImVec2(viewport->Pos.x, viewport->Pos.y + viewport->Size.y - status_h));
    ImGui::SetNextWindowSize(ImVec2(viewport->Size.x, status_h));
    ImGui::Begin("###pmx_status", nullptr,
                 ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove |
                     ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoFocusOnAppearing |
                     ImGuiWindowFlags_NoNav | ImGuiWindowFlags_NoScrollbar |
                     ImGuiWindowFlags_NoBringToFrontOnFocus);
    {
        const ImVec2 bar = ImGui::GetWindowPos();
        ImGui::GetWindowDrawList()->AddLine(
            ImVec2(bar.x, bar.y + 0.5f),
            ImVec2(bar.x + ImGui::GetWindowWidth(), bar.y + 0.5f),
            ImGui::GetColorU32(ImGuiCol_Separator), 1.0f);
        // 状态文本按剩余宽度裁剪，避免长路径盖住右侧统计。
        const ImVec2 text_pos = ImGui::GetCursorScreenPos();
        const float stats_w = ImGui::CalcTextSize(stats).x;
        const float left_w =
            std::max(0.0f, ImGui::GetWindowWidth() - stats_w - pmxui::scale(28.0f));
        ImGui::PushClipRect(
            text_pos,
            ImVec2(text_pos.x + left_w, text_pos.y + ImGui::GetTextLineHeight() + 2.0f), true);
        ImGui::TextUnformatted(status.c_str());
        ImGui::PopClipRect();
        ImGui::SameLine(
            std::max(0.0f, ImGui::GetWindowWidth() - stats_w - pmxui::scale(10.0f)));
        ImGui::TextDisabled("%s", stats);
    }
    ImGui::End();
    ImGui::PopStyleColor();
    ImGui::PopStyleVar(3);

    // ------------------------------------------------------------ 检查器
    const float max_w = std::max(pmxui::scale(320.0f), viewport->Size.x - margin * 2.0f);
    const float max_h = std::max(pmxui::scale(240.0f),
                                 viewport->Size.y - menu_h - status_h - margin * 2.0f);
    ImGui::SetNextWindowPos(ImVec2(viewport->Pos.x + margin, viewport->Pos.y + menu_h + margin),
                            ImGuiCond_FirstUseEver);
    ImGui::SetNextWindowSize(ImVec2(std::min(pmxui::scale(580.0f), max_w), max_h),
                             ImGuiCond_FirstUseEver);
    ImGui::SetNextWindowSizeConstraints(ImVec2(pmxui::scale(320.0f), pmxui::scale(240.0f)),
                                        ImVec2(max_w, max_h));
    // 窗口 ID 固定为 ###inspector，切换模式只改标题，位置/尺寸保持不变。
    ImGui::Begin(preview_mode ? "预览###inspector" : "检查器###inspector");

    // 模型名 + 脏标记 + 文件路径，作为检查器标题区的上下文。
    const std::string doc_name =
        !model.name.empty() ? model.name
                            : (model_path.empty() ? std::string("未加载模型")
                                                  : std::string("未命名模型"));
    ImGui::PushStyleColor(ImGuiCol_Text, pmxtheme::accent());
    ImGui::TextUnformatted(doc_name.c_str());
    ImGui::PopStyleColor();
    if (preview_mode) {
        ImGui::SameLine();
        ImGui::TextDisabled("只读预览");
    } else if (dirty) {
        ImGui::SameLine();
        ImGui::TextColored(pmxtheme::warning(), "● 未保存");
    }
    // 标题区只放文件名，完整路径留作悬停提示，避免长路径被窗口边缘截断。
    std::string file_label = model_path;
    const std::size_t last_slash = file_label.find_last_of("/\\");
    if (last_slash != std::string::npos && last_slash + 1 < file_label.size())
        file_label = file_label.substr(last_slash + 1);
    ImGui::TextDisabled("%s", model_path.empty() ? "拖入 .pmx / .vpd 文件即可载入"
                                                 : file_label.c_str());
    if (!model_path.empty()) ImGui::SetItemTooltip("%s", model_path.c_str());

    if (!error.empty()) {
        ImGui::PushStyleColor(ImGuiCol_Text, pmxtheme::danger());
        ImGui::TextWrapped("%s", error.c_str());
        ImGui::PopStyleColor();
        ImGui::SameLine();
        if (ImGui::SmallButton("清除")) error.clear();
    }
    ImGui::Spacing();

    // 主操作按钮用强调色，次要操作保持常规按钮。
    const ImVec4 accent = pmxtheme::accent();
    const ImVec4 accent_hover(std::min(1.0f, accent.x * 1.15f),
                              std::min(1.0f, accent.y * 1.12f),
                              std::min(1.0f, accent.z * 1.05f), accent.w);
    const ImVec4 accent_active(accent.x * 0.85f, accent.y * 0.85f, accent.z * 0.85f, accent.w);
    ImGui::PushStyleColor(ImGuiCol_Button, accent);
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, accent_hover);
    ImGui::PushStyleColor(ImGuiCol_ButtonActive, accent_active);
    ImGui::PushStyleColor(ImGuiCol_Text, pmxtheme::accent_text());
    if (ImGui::Button("打开 PMX…", ImVec2(pmxui::scale(120.0f), 0.0f))) open_pmx();
    ImGui::PopStyleColor(4);

    ImGui::SameLine();
    if (preview_mode) {
        ImGui::TextDisabled("可摆姿 · 数据只读（Ctrl+M 回编辑）");
    } else {
        ImGui::BeginDisabled(pose == nullptr);
        if (ImGui::Button("保存")) save();
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
            ImGui::SetTooltip("保存到当前文件（Ctrl+S）");
        ImGui::EndDisabled();
    }

    // 撤销 / 重做两种模式都显示：预览模式只允许撤销摆姿条目，数据快照会被拦下。
    ImGui::SameLine();
    ImGui::BeginDisabled(!can_undo());
    if (ImGui::Button("撤销")) undo();
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled) && can_undo())
        ImGui::SetTooltip("撤销：%s", undo_label().c_str());
    ImGui::EndDisabled();

    ImGui::SameLine();
    ImGui::BeginDisabled(!can_redo());
    if (ImGui::Button("重做")) redo();
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled) && can_redo())
        ImGui::SetTooltip("重做：%s", redo_label().c_str());
    ImGui::EndDisabled();

    if (!pose) {
        ImGui::Spacing();
        ImGui::TextDisabled("尚未加载模型：拖入 .pmx 文件，或使用「文件 → 打开 PMX…」");
    }
    ImGui::Spacing();
    ImGui::Separator();

    if (ImGui::BeginTabBar("##inspector_tabs")) {
        auto tab = [this](const char* name, void (*fn)(Viewer&)) {
            // 视口双击选中的对象在对应面板里可见：自动把该标签切到前台。
            const ImGuiTabItemFlags flags =
                reveal_tab && std::strcmp(reveal_tab, name) == 0
                    ? ImGuiTabItemFlags_SetSelected
                    : ImGuiTabItemFlags_None;
            if (ImGui::BeginTabItem(name, nullptr, flags)) {
                fn(*this);
                ImGui::EndTabItem();
            }
        };
        if (preview_mode) {
            // 预览模式只保留高频控制：动作、时间线、形态、物理、附件。
            // 检索 / 场景 / 相机 / 灯光 / 烘焙 / 输出 / 设置 改为菜单打开的工具窗口。
            tab("动作", &panel_motion);
            if (pmx::modules().timeline) tab("时间线", &panel_timeline);
            tab("形态", &panel_preview_morph);
            tab("物理", &panel_preview_physics);
            tab("附件", &panel_accessory);
        } else {
            // 编辑模式保留数据编辑页；场景 / 灯光 / 肉体 / 设置 同样移到菜单。
            tab("信息", &panel_info);
            tab("骨骼", &panel_bone);
            tab("表示枠", &panel_frame);
            tab("顶点", &panel_vertex);
            tab("材质", &panel_material);
            tab("面", &panel_face);
            tab("形态", &panel_morph);
            tab("物理", &panel_physics);
            tab("柔体", &panel_soft);
            tab("附件", &panel_accessory);
        }
        ImGui::EndTabBar();
    }
    ImGui::End();

    // ------------------------------------------------------------ 工具窗口
    // 低频功能从检查器页签移出，按需从菜单打开；默认全部关闭，避免主面板臃肿。
    const ImVec2 viewport_center = ImGui::GetMainViewport()->GetCenter();
    auto tool_window = [&](const char* title, const char* id, bool* open, void (*fn)(Viewer&),
                           float width, float height) {
        if (!*open) return;
        const std::string label = std::string(title) + "###" + id;
        ImGui::SetNextWindowPos(viewport_center, ImGuiCond_FirstUseEver, ImVec2(0.5f, 0.5f));
        ImGui::SetNextWindowSize(ImVec2(pmxui::scale(width), pmxui::scale(height)),
                                 ImGuiCond_FirstUseEver);
        if (ImGui::Begin(label.c_str(), open, ImGuiWindowFlags_NoCollapse)) fn(*this);
        ImGui::End();
    };
    if (preview_mode && pose)
        tool_window("检索", "search_window", &show_search_window, &panel_preview_search, 420, 520);
    tool_window("场景模型", "scene_window", &show_scene_window, &panel_scene, 460, 420);
    tool_window("相机", "camera_window", &show_camera_window, &panel_camera, 440, 560);
    tool_window("灯光", "light_window", &show_light_window, &panel_light, 420, 520);
    if (pmx::modules().bake)
        tool_window("烘焙", "bake_window", &show_bake_window, &panel_bake, 440, 400);
    if (pmx::modules().render_output || pmx::modules().audio)
        tool_window("渲染输出", "output_window", &show_output_window, &panel_output, 500, 620);
    if (kFleshEnabled)
        tool_window("肉体", "flesh_window", &show_flesh_window, &panel_flesh, 460, 640);
    tool_window("设置", "settings_window", &show_settings_window, &panel_settings, 560, 640);

    // 标签切换要等下一帧 TabBarLayout 才生效，保持两帧后清零，避免一直强制选中。
    // 放在工具窗口之后，保证双击选中时检索窗口也能拿到两帧滚动机会。
    if (reveal_frames > 0 && --reveal_frames == 0) {
        reveal_tab = nullptr;
        reveal_selection = false;
    }
}

void Viewer::draw_close_confirm() {
    if (!close_requested) return;
    const bool model_unsaved = dirty;
    const bool motion_unsaved = motion_dirty_edit;
    const bool camera_unsaved = camera_motion.dirty;
    if (!model_unsaved && !motion_unsaved && !camera_unsaved) {
        close_requested = false;
        if (GLFWwindow* current = glfwGetCurrentContext())
            glfwSetWindowShouldClose(current, 1);
        return;
    }
    const char* title = "未保存的修改###pmx_close_confirm";
    if (!ImGui::IsPopupOpen(title)) {
        ImGui::OpenPopup(title);
        ImGui::SetNextWindowPos(ImGui::GetMainViewport()->GetCenter(), ImGuiCond_Appearing,
                                ImVec2(0.5f, 0.5f));
    }
    if (ImGui::BeginPopupModal(title, nullptr, ImGuiWindowFlags_AlwaysAutoResize)) {
        if (model_unsaved) ImGui::TextUnformatted("模型有未保存的修改。");
        if (motion_unsaved) ImGui::TextUnformatted("模型动作（时间线 / VMD）有未保存的修改。");
        if (camera_unsaved) ImGui::TextUnformatted("相机动作有未保存的修改（独立的相机 VMD）。");
        ImGui::TextDisabled("退出后这些修改会丢失。");
        ImGui::Separator();
        const float w = pmxui::scale(108.0f);
        if (ImGui::Button("全部保存并退出", ImVec2(w, 0))) {
            bool ok = true;
            if (model_unsaved) ok = save_model_dialog(false);
            if (ok && motion_unsaved) ok = save_motion_dialog();
            if (ok && camera_unsaved) ok = save_camera_dialog();
            if (ok) {
                close_requested = false;
                ImGui::CloseCurrentPopup();
                if (GLFWwindow* current = glfwGetCurrentContext())
                    glfwSetWindowShouldClose(current, 1);
            } else {
                status = "保存未完成（已取消或保存失败），仍停留在编辑器中";
            }
        }
        if (motion_unsaved || camera_unsaved) {
            ImGui::SameLine();
            if (ImGui::Button("只保存动作与相机", ImVec2(w, 0))) {
                bool ok = true;
                if (motion_unsaved) ok = save_motion_dialog();
                if (ok && camera_unsaved) ok = save_camera_dialog();
                if (ok) {
                    close_requested = false;
                    ImGui::CloseCurrentPopup();
                    if (GLFWwindow* current = glfwGetCurrentContext())
                        glfwSetWindowShouldClose(current, 1);
                } else {
                    status = "动作保存未完成（已取消或保存失败），仍停留在编辑器中";
                }
            }
        }
        ImGui::SameLine();
        if (ImGui::Button("不保存退出", ImVec2(w, 0))) {
            close_requested = false;
            ImGui::CloseCurrentPopup();
            if (GLFWwindow* current = glfwGetCurrentContext())
                glfwSetWindowShouldClose(current, 1);
        }
        ImGui::SameLine();
        if (ImGui::Button("取消", ImVec2(w, 0)) ||
            ImGui::IsKeyPressed(ImGuiKey_Escape, false)) {
            close_requested = false;
            ImGui::CloseCurrentPopup();
        }
        ImGui::EndPopup();
    } else {
        // 弹窗被外部关闭（例如点击窗口关闭按钮的二次请求）时取消退出。
        close_requested = false;
    }
}


void Viewer::draw_scene(int fb_w, int fb_h) {
    settings.show_mesh = show_mesh;
    settings.show_bones = show_bones;
    settings.show_rigid = show_rigid;
    settings.show_joints = show_joints;
    settings.bone_visible = bone_visible;
    settings.use_gpu_skinning = use_gpu;
    settings.wireframe = wireframe;
    settings.grid = grid;
    settings.outline = outline;
    settings.preview_alpha = preview_alpha;
    settings.bone_alpha = bone_alpha;
    settings.rigid_alpha = rigid_alpha;
    settings.joint_alpha = joint_alpha;
    settings.focus_selection = focus_overlay;
    settings.toon = toon;
    settings.rim = rim;
    settings.toon_edge = toon_edge;
    settings.background = {bg[0], bg[1], bg[2]};
    settings.bg_brightness = bg_brightness;
    settings.model_brightness = model_brightness;
    settings.grid_minor = {grid_minor[0], grid_minor[1], grid_minor[2]};
    settings.grid_major = {grid_major[0], grid_major[1], grid_major[2]};
    settings.grid_axis_x = {grid_axis_x[0], grid_axis_x[1], grid_axis_x[2]};
    settings.grid_axis_z = {grid_axis_z[0], grid_axis_z[1], grid_axis_z[2]};
    settings.light_dir = {light[0], light[1], light[2]};
    settings.light_color = {light_color[0], light_color[1], light_color[2]};
    settings.light_intensity = light_intensity;
    settings.ambient_color = {ambient[0], ambient[1], ambient[2]};
    settings.show_light = show_light;
    settings.shadows = shadows;
    settings.shadow_strength = shadow_strength;
    settings.shadow_softness = shadow_softness;
    settings.shadow_ground = shadow_ground;
    settings.material_ext = material_ext;
    settings.normal_strength = normal_strength;
    settings.normal_auto = normal_auto;

    // 肉体参数与当前时间轴帧（烘焙缓存按整数帧查找）。
    const pmx::RenderSettings fs = flesh_render_settings();
    settings.flesh = fs.flesh;
    settings.flesh_gpu = fs.flesh_gpu;
    settings.flesh_range = fs.flesh_range;
    settings.flesh_dent = fs.flesh_dent;
    settings.flesh_bulge = fs.flesh_bulge;
    settings.flesh_width = fs.flesh_width;
    settings.flesh_firmness = fs.flesh_firmness;
    settings.flesh_region_bone = fs.flesh_region_bone;
    settings.flesh_region_firmness = fs.flesh_region_firmness;
    settings.flesh_taper = fs.flesh_taper;
    settings.flesh_taper_reach = fs.flesh_taper_reach;
    settings.flesh_taper_falloff = fs.flesh_taper_falloff;
    settings.flesh_colliders = fs.flesh_colliders;
    settings.show_flesh_colliders = fs.show_flesh_colliders;
    settings.flesh_cache = fs.flesh_cache;
    settings.flesh_smooth = fs.flesh_smooth;
    settings.flesh_frame = fs.flesh_frame;

    // 场景相机 gizmo：有相机动作就显示机位线框；从相机视角取景时不画自己。
    settings.show_camera = false;
    settings.camera_valid = false;
    if (preview_mode && camera_gizmo && !camera_view && camera_motion.loaded()) {
        pmx::OrbitCamera track_cam;
        if (camera_motion_orbit(track_cam)) {
            settings.camera_valid = true;
            settings.camera_eye = track_cam.eye();
            settings.camera_target = track_cam.target;
            settings.camera_fov = track_cam.fov;
            settings.camera_ortho = track_cam.ortho;
            settings.camera_ortho_scale = track_cam.ortho_scale;
            const int ow = output.width > 0 ? output.width : 1920;
            const int oh = output.height > 0 ? output.height : 1080;
            settings.camera_aspect = static_cast<float>(ow) / static_cast<float>(oh);
            settings.show_camera = true;
        }
    }

    if (!pose) {
        const pmx::Vec3 clear = pmx::effective_background(settings);
        glClearColor(clear.x, clear.y, clear.z, 1.0f);
        glClear(glc::GL_COLOR_BUFFER_BIT | glc::GL_DEPTH_BUFFER_BIT);
        return;
    }
    const float aspect = static_cast<float>(fb_w) / static_cast<float>(std::max(1, fb_h));
    const pmx::Mat4 view = camera.view();
    const pmx::Mat4 proj = camera.projection(aspect);
    renderer.render(active_model(), *pose, physics_ptr, view, proj, fb_w, fb_h, settings,
                    selection);
    // 多模型场景：在同一个目标上追加其余模型（各自保留地面投影）。
    render_scene_models(settings, view, proj, fb_w, fb_h);
    // GPU 肉体是否可用 / 本帧是否命中，反馈给面板显示。
    flesh_gpu_available = renderer.flesh_gpu_available();
    flesh_gpu_active = renderer.flesh_gpu_active();
}

bool Viewer::apply_vpd_file(const std::string& path, std::string* err) {
    if (!pose) {
        if (err) *err = "尚未加载模型";
        return false;
    }
    // VPD 姿态同样属于预览模式：编辑视图只显示模型原始姿态。
    if (!preview_mode) {
        if (err) *err = "VPD 姿态只在预览模式使用，请先切换到预览模式（Ctrl+M）";
        return false;
    }
    try {
        const pmx::VpdFile vpd = pmx::load_vpd(path);
        push_pose_undo("导入 VPD");
        // 先清空旧形态，避免上一个 VPD 的权重残留。
        std::fill(morph_values.begin(), morph_values.end(), 0.0f);
        morph_weights.clear();
        clear_manual_pose();
        const pmx::VpdMatchResult result =
            pmx::apply_vpd(model, *pose, vpd, &morph_weights);
        for (const auto& [index, weight] : morph_weights)
            if (index >= 0 && index < static_cast<int>(morph_values.size()))
                morph_values[static_cast<std::size_t>(index)] = weight;
        morph_dirty = true;
        pose->solve_ik();
        pose->world();
        vpd_path = path;
        status = "已应用 VPD " + path + "（" + std::to_string(result.matched) + "/" +
                 std::to_string(result.total) + " 骨骼匹配）";
        return true;
    } catch (const std::exception& e) {
        if (err) *err = e.what();
        return false;
    }
}

bool Viewer::load_vmd_file(const std::string& path, std::string* err, bool merge) {
    if (!pose) {
        if (err) *err = "尚未加载模型";
        return false;
    }
    // VMD 动作只在预览模式使用（PmxEditor 的 TransformView），编辑模式只改数据。
    if (!preview_mode) {
        if (err) *err = "VMD 动作只在预览模式使用，请先切换到预览模式（Ctrl+M）";
        return false;
    }
    try {
        auto loaded = std::make_unique<pmx::VmdMotion>(pmx::load_vmd(path));
        // VMD 文件可以同时带模型动作与相机动作；这里按内容拆分到独立的两份状态。
        pmx::CameraTrack camera_track = pmx::camera_track_from_vmd(*loaded);
        const bool has_camera = !camera_track.empty();
        const bool has_model =
            !loaded->bone_tracks.empty() || !loaded->morph_tracks.empty();
        if (!has_model && !has_camera) {
            if (err) *err = "VMD 里没有动作或相机帧";
            return false;
        }

        // 已有模型动作时叠加：保留原动作，把新文件的轨道合并进来同时播放。
        const bool stacking = merge && motion != nullptr;
        if (!stacking) {
            motion_frame = 0.0f;
            motion_speed = 1.0f;
        }
        if (has_model) {
            // Viewer::motion 只保存模型动作；相机帧已拆进 camera_track。
            loaded->camera_track.clear();
            loaded->max_frame = loaded->model_max_frame();
            if (stacking) {
                const pmx::VmdBinding new_binding = pmx::bind_vmd(model, *loaded);
                pmx::merge_vmd(*motion, *loaded);
                motion_binding = pmx::bind_vmd(model, *motion);
                if (pmx::modules().timeline) {
                    if (timeline.clip) {
                        pmx::merge_clip(*timeline.clip,
                                        pmx::from_vmd(*loaded, new_binding));
                        timeline.binding = motion_binding;
                    } else {
                        timeline_sync_from_motion(*this, true);
                    }
                }
                if (motion_sources.empty() && !motion->source.empty())
                    motion_sources.push_back(motion->source);
                if (std::find(motion_sources.begin(), motion_sources.end(), path) ==
                    motion_sources.end())
                    motion_sources.push_back(path);
                if (motion_frame > static_cast<float>(motion->max_frame))
                    motion_frame = static_cast<float>(motion->max_frame);
                motion_dirty = true;
                apply_motion_frame();
            } else {
                motion = std::move(loaded);
                motion_binding = pmx::bind_vmd(model, *motion);
                motion_loop = true;
                motion_playing = motion->max_frame > 0;
                motion_dirty = true;
                vmd_path = path;
                motion_sources.clear();
                motion_sources.push_back(path);
                // 时间线以 clip 为编辑对象；导入时同步一份，之后两者保持一致。
                if (pmx::modules().timeline) {
                    timeline_sync_from_motion(*this);
                    timeline.enabled = true;
                    motion_dirty_edit = false;
                }
                clear_manual_pose();
                apply_motion_frame();  // 先落到第 0 帧，物理复位也以该帧为初始姿态
            }
        }

        if (has_camera) {
            camera_motion.track = std::move(camera_track);
            camera_motion.source = path;
            camera_motion.dirty = false;
            // 纯相机 VMD：直接进入相机视角，省去再按一次 0。
            if (!has_model) {
                camera_before_view = camera;
                camera_view = true;
            }
            if (camera_view) apply_camera_motion();
            if (!stacking)
                motion_playing = has_model ? (motion_playing || camera_view)
                                           : (camera_motion.max_frame() > 0);
            else if (!has_model && camera_motion.max_frame() > 0)
                motion_playing = true;
        }

#ifdef PMX_ENABLE_PHYSICS
        if (has_model && physics_enabled) reset_physics();
#endif

        if (has_model) {
            const pmx::VmdMotion& m = *motion;
            const std::string prefix = stacking ? "已叠加 VMD " : "已导入 VMD ";
            status = prefix + path + "（骨骼 " +
                     std::to_string(motion_binding.bone_matched) + "/" +
                     std::to_string(m.bone_tracks.size()) + " 匹配 · 形态 " +
                     std::to_string(motion_binding.morph_matched) + "/" +
                     std::to_string(m.morph_tracks.size()) + " 匹配 · 模型动作 " +
                     std::to_string(m.model_max_frame()) + " 帧";
            if (stacking)
                status += " · 已叠加 " + std::to_string(motion_sources.size()) + " 个 VMD";
            if (has_camera)
                status += " · 相机 " + std::to_string(camera_motion.track.keys.size()) +
                          " 帧（独立）";
            status += "）";
        } else {
            status = "已导入 VMD 相机动作 " + path + "（" +
                     std::to_string(camera_motion.track.keys.size()) +
                     " 帧 · 已进入相机视角，0 退出）";
        }
        return true;
    } catch (const std::exception& e) {
        if (err) *err = e.what();
        return false;
    }
}

bool Viewer::load_vmd_files(const std::vector<std::string>& paths, std::string* err,
                            bool merge) {
    if (paths.empty()) return false;
    std::string last_error;
    int loaded = 0;
    for (std::size_t i = 0; i < paths.size(); ++i) {
        // merge=true 时全部叠加到当前动作；否则第一个替换、其余叠加。
        const bool stack = merge || i > 0;
        std::string e;
        if (!load_vmd_file(paths[i], &e, stack)) {
            last_error = e;
            break;
        }
        ++loaded;
    }
    if (loaded == 0) {
        if (err) *err = last_error.empty() ? "VMD 导入失败" : last_error;
        return false;
    }
    if (loaded < static_cast<int>(paths.size())) {
        if (err) *err = last_error;
        return false;
    }
    return true;
}

bool Viewer::load_camera_file(const std::string& path, std::string* err) {
    if (!pose) {
        if (err) *err = "尚未加载模型";
        return false;
    }
    if (!preview_mode) {
        if (err) *err = "相机动作只在预览模式使用，请先切换到预览模式（Ctrl+M）";
        return false;
    }
    try {
        const pmx::VmdMotion loaded = pmx::load_vmd(path);
        pmx::CameraTrack track = pmx::camera_track_from_vmd(loaded);
        if (track.empty()) {
            if (err) *err = "这个 VMD 没有相机帧";
            return false;
        }
        camera_motion.track = std::move(track);
        camera_motion.source = path;
        camera_motion.dirty = false;
        if (!camera_view) {
            camera_before_view = camera;
            camera_view = true;
        }
        apply_camera_motion();
        motion_playing = camera_motion.max_frame() > 0;
        status = "已导入相机动作 " + path + "（" +
                 std::to_string(camera_motion.track.keys.size()) + " 帧）";
        return true;
    } catch (const std::exception& e) {
        if (err) *err = e.what();
        return false;
    }
}

void Viewer::clear_camera_motion() {
    const bool was_viewing = camera_view;
    camera_view = false;
    if (was_viewing) camera = camera_before_view;
    camera_motion = CameraMotion{};
    status = "已清除相机动作（模型动作保留）";
}

void Viewer::clear_motion() {
    motion.reset();
    motion_binding = pmx::VmdBinding{};
    motion_sources.clear();
    motion_frame = 0.0f;
    motion_playing = false;
    motion_dirty = false;
    vmd_path.clear();
    timeline_clear(*this);
    clear_manual_pose();
    status = "已清除模型动作（相机动作保留）";
    if (physics_enabled) settle_physics();
}

void Viewer::apply_motion_frame() {
    if (!pose) return;
    // 时间线载入后以 clip 为准：两者初始内容一致，之后编辑只改 clip。
    const bool use_clip = pmx::modules().timeline && preview_mode && timeline.clip;
    if (!use_clip && !motion) return;
    pmx::MorphWeights weights;
    if (use_clip)
        pmx::evaluate_clip(*timeline.clip, motion_frame, *pose, &weights);
    else
        pmx::evaluate_vmd(*motion, motion_binding, motion_frame, *pose, &weights);
    // 只取消被手动摆过的那几根骨骼：evaluate_vmd 会整体 reset，这里把手动值写回去。
    if (!motion_muted_bones.empty()) {
        for (int b : motion_muted_bones) {
            if (b < 0 || b >= pose->n) continue;
            const auto r = motion_muted_rot.find(b);
            const auto t = motion_muted_trans.find(b);
            if (r != motion_muted_rot.end())
                pose->base_rot[static_cast<std::size_t>(b)] = r->second;
            if (t != motion_muted_trans.end())
                pose->base_trans[static_cast<std::size_t>(b)] = t->second;
        }
        pose->apply(&weights);
    }
    // VMD 的 reset 会清空 IK 开关，把「手动旋转时临时关闭」的链重新关掉。
    apply_manual_ik_mutes();
    if (!same_morph_weights(weights, morph_weights)) {
        morph_weights = std::move(weights);
        std::fill(morph_values.begin(), morph_values.end(), 0.0f);
        for (const auto& [index, weight] : morph_weights)
            if (index >= 0 && index < static_cast<int>(morph_values.size()))
                morph_values[static_cast<std::size_t>(index)] = weight;
        morph_dirty = true;
    }
    pose->invalidate_world();
    // 新动作帧已经写入 base_rot，需要重新解 IK。
    if (preview_mode) ik_dirty = true;
}

void Viewer::update_motion(float dt) {
    const bool use_clip = pmx::modules().timeline && timeline.clip != nullptr;
    const bool has_model = motion != nullptr || use_clip;
    const bool has_camera = camera_motion.loaded();
    if ((!has_model && !has_camera) || !pose) return;
    // VMD 动作只在预览模式（PmxEditor 的 TransformView）使用；编辑模式始终显示
    // 模型原始姿态，避免动作覆盖与物理回写混进数据编辑视图。
    if (!preview_mode) return;
    bool jumped = false;
    if (motion_playing) {
        int last_frame = 0;
        if (use_clip)
            last_frame = timeline.model_max_frame();
        else if (motion)
            last_frame = std::max(0, motion->max_frame);
        // 相机动作独立但共用播放头：场景长度取两者较长者。
        last_frame = std::max(last_frame, camera_motion.max_frame());
        const float end = static_cast<float>(last_frame);
        // VMD 帧号按 30 fps 计；单帧 dt 上限 0.1s，避免拖动窗口后跳帧。
        float next = motion_frame + std::min(dt, 0.1f) * 30.0f * motion_speed;
        if (end <= 0.0f) {
            next = 0.0f;
        } else if (next > end) {
            if (motion_loop) {
                next = std::fmod(next, end);
                jumped = true;
            } else {
                next = end;
                motion_playing = false;
            }
        }
        motion_frame = std::max(0.0f, next);
        motion_dirty = true;
    }
    if (motion_dirty) {
        apply_motion_frame();
        // 相机只在播放头变化时接管：暂停后手动调整机位，K 才能记录新的相机帧。
        if (camera_view) apply_camera_motion();
        motion_dirty = false;
    }
    timeline.frame = motion_frame;
    // 循环回绕会把姿态从末帧瞬移到首帧。MMD / Blender 播放时不会重摆刚体，
    // 这里只清速度：重摆会把几十节的袖链瞬间扯断，之后就被甩飞。
    if (jumped) settle_physics();
}

void Viewer::sync_audio() {
    if (!audio || !audio->loaded()) return;
    const bool use_clip = pmx::modules().timeline && timeline.clip != nullptr;
    const bool should_play = preview_mode && motion_playing &&
                             (motion != nullptr || use_clip || camera_motion.loaded());
    if (!should_play) {
        if (audio->playing()) audio->stop();
        return;
    }
    const double target = static_cast<double>(motion_frame) / 30.0 + audio_offset;
    if (target < 0.0) {
        if (audio->playing()) audio->stop();
        return;
    }
    if (target >= audio->duration()) {
        if (audio->playing()) audio->stop();
        return;
    }
    // 正常播放时位置由设备自行推进；只在明显偏离时重新对齐（首播 / 回绕 / 跳帧）。
    if (!audio->playing() || std::fabs(audio->position() - target) > 0.15) {
        audio->play(target);
    }
}

bool Viewer::camera_motion_orbit_at(double frame, pmx::OrbitCamera& out) const {
    if (camera_motion.track.empty()) return false;
    pmx::AnimCameraKey key;
    if (!pmx::sample_camera_track(camera_motion.track.keys, frame, key)) return false;
    // MMD 相机：注视点 + 欧拉旋转 + 距离；换算成轨道相机的 yaw / pitch。
    const pmx::Quat q = pmx::camera_rot_quat(key.rot);
    const pmx::Vec3 local{0.0f, 0.0f, -key.distance};
    // 用四元数旋转 (0,0,-distance) 得到相对注视点的偏移。
    const pmx::Vec3 u{q.x, q.y, q.z};
    const pmx::Vec3 t = pmx::cross(u, local) * 2.0f;
    const pmx::Vec3 dir = local + t * q.w + pmx::cross(u, t);
    const pmx::Vec3 eye = key.target + dir;
    const pmx::Vec3 offset = eye - key.target;
    const float len = pmx::length(offset);
    if (len < 1e-4f) return false;
    out.target = key.target;
    out.distance = len;
    out.yaw = std::atan2(offset.x, offset.z);
    out.pitch = std::asin(std::clamp(offset.y / len, -1.0f, 1.0f));
    out.fov = static_cast<float>(key.fov);
    // MMD 相机的「透视」关闭时用正交：取景高度按注视点处的透视画幅换算，
    // 切换前后构图一致。
    out.ortho = !key.perspective;
    out.ortho_scale = std::max(0.05f, 2.0f * len * std::tan(out.fov * pmx::kPi / 360.0f));
    return true;
}

void Viewer::apply_camera_motion() {
    if (!camera_view) return;
    pmx::OrbitCamera orbit;
    if (camera_motion_orbit_at(motion_frame, orbit)) camera = orbit;
}

void Viewer::toggle_camera_view() {
    if (!preview_mode) {
        status = "相机视角只在预览模式使用（Ctrl+M 切换）";
        return;
    }
    if (!camera_view) {
        camera_before_view = camera;
        pmx::OrbitCamera orbit;
        if (camera_motion_orbit_at(motion_frame, orbit)) {
            camera = orbit;
            status = "相机视角：0 返回自由视角";
        } else {
            // 没有相机动作时，当前视角就是默认相机：照样可以进入取景，
            // 调整好构图后按 K 记录，第一帧记录后默认相机就变成相机动作。
            status = "相机视角（默认相机）：调整视角后按 K 记录关键帧，0 返回自由视角";
        }
        camera_view = true;
    } else {
        camera_view = false;
        camera = camera_before_view;
        status = "已退出相机视角";
    }
}

void on_drop(GLFWwindow* window, int count, const char** paths) {
    auto* viewer = static_cast<Viewer*>(glfwGetWindowUserPointer(window));
    if (!viewer || count <= 0) return;
    auto ends = [](const std::string& path, const char* ext) {
        const std::size_t n = std::strlen(ext);
        return path.size() >= n &&
               std::equal(ext, ext + n, path.end() - n,
                          [](char a, char b) {
                              return std::tolower(static_cast<unsigned char>(a)) ==
                                     std::tolower(static_cast<unsigned char>(b));
                          });
    };

    // 一次拖入多个 PMX：没有主模型时第一个作为主模型，其余追加到场景；
    // 已有主模型时全部作为场景模型追加。
    std::vector<std::string> pmx_paths;
    for (int i = 0; i < count; ++i) {
        const std::string path = paths[i];
        if (ends(path, ".pmx")) pmx_paths.push_back(path);
    }
    if (!pmx_paths.empty()) {
        std::size_t begin = 0;
        if (!viewer->pose) {
            std::string err;
            if (!viewer->load_model(pmx_paths[0], &err)) {
                viewer->error = err;
                return;
            }
            begin = 1;
        }
        for (; begin < pmx_paths.size(); ++begin) {
            std::string err;
            if (!viewer->add_scene_model(pmx_paths[begin], &err)) {
                viewer->error = err;
                return;
            }
        }
        viewer->error.clear();
        viewer->status = "已载入 " + std::to_string(pmx_paths.size()) + " 个 PMX";
        return;
    }

    // 一次拖入多个 VMD：全部叠加播放（已有模型动作时保留原动作）。
    std::vector<std::string> vmd_paths;
    for (int i = 0; i < count; ++i) {
        const std::string path = paths[i];
        if (ends(path, ".vmd")) vmd_paths.push_back(path);
    }
    if (!vmd_paths.empty()) {
        std::string err;
        if (!viewer->load_vmd_files(vmd_paths, &err, true)) viewer->error = err;
        else viewer->error.clear();
        return;
    }

    const std::string path = paths[0];
    if (ends(path, ".vpd")) {
        std::string err;
        if (!viewer->apply_vpd_file(path, &err)) viewer->error = err;
        else viewer->error.clear();
    }
}


#ifdef _WIN32
// 让系统标题栏跟随深色主题；Win10 20H1+ 用属性 20，旧版本回退到 19。
void apply_native_title_bar(GLFWwindow* window, bool dark) {
    HWND hwnd = glfwGetWin32Window(window);
    if (!hwnd) return;
    const BOOL value = dark ? TRUE : FALSE;
    if (FAILED(DwmSetWindowAttribute(hwnd, 20, &value, sizeof(value))))
        DwmSetWindowAttribute(hwnd, 19, &value, sizeof(value));
    // 部分系统不会立即重绘非客户区，强制一次框架刷新让标题栏换色可见。
    SetWindowPos(hwnd, nullptr, 0, 0, 0, 0,
                 SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE | SWP_FRAMECHANGED);
}
#endif

// 以 GUI 子系统启动时没有控制台，错误信息需要同时弹窗，否则会静默退出。
static void report_error(const std::string& message) {
    std::fprintf(stderr, "%s\n", message.c_str());
#ifdef _WIN32
    const int len = ::MultiByteToWideChar(CP_UTF8, 0, message.data(),
                                          static_cast<int>(message.size()), nullptr, 0);
    if (len > 0) {
        std::wstring wide(static_cast<std::size_t>(len), L'\0');
        ::MultiByteToWideChar(CP_UTF8, 0, message.data(), static_cast<int>(message.size()),
                              wide.data(), len);
        ::MessageBoxW(nullptr, wide.c_str(), L"PmxStudio", MB_OK | MB_ICONERROR);
    }
#endif
}

// args 已在入口处由 pmx::utf8_args 转成 UTF-8：Windows 的 CRT argv 按 ANSI 代码页解码，
// 中文/日文路径会变成乱码，所以不直接用 argv。
static int run_viewer(const std::vector<std::string>& args) {
    // 任何漏网的 C++ 异常都先写日志再结束进程，方便定位 Windows 上的 0xC0000409。
    std::set_terminate(on_terminate);
    if (!glfwInit()) {
        report_error("GLFW 初始化失败");
        return 1;
    }
    glfwWindowHint(GLFW_CONTEXT_VERSION_MAJOR, 4);
    glfwWindowHint(GLFW_CONTEXT_VERSION_MINOR, 6);
    glfwWindowHint(GLFW_OPENGL_PROFILE, GLFW_OPENGL_CORE_PROFILE);
    glfwWindowHint(GLFW_SAMPLES, 4);
    // 描边依赖模板缓冲（与 Python 版相同的倒置壳遮罩算法）。
    glfwWindowHint(GLFW_STENCIL_BITS, 8);

    // 主窗口先隐藏创建：启动期间只显示居中的小加载窗，加载完成后才显示主窗口。
    glfwWindowHint(GLFW_VISIBLE, GLFW_FALSE);
    GLFWwindow* window = glfwCreateWindow(1440, 900, "PmxStudio", nullptr, nullptr);
    if (!window) {
        report_error("无法创建 OpenGL 4.6 窗口");
        glfwTerminate();
        return 1;
    }
    glfwMakeContextCurrent(window);
    glfwSwapInterval(1);
    glfwSetDropCallback(window, on_drop);

    // ---- 分辨率 / DPI 适配
    // ImGui 的坐标单位是屏幕坐标：Windows/X11 上 framebuffer 与窗口等大，需要按
    // content scale 手动放大字体与控件；macOS 的 framebuffer 已是 content scale 倍，
    // 两者相除后缩放因子自动为 1，不会二次放大。
    int win_w = 0, win_h = 0, fb_w0 = 0, fb_h0 = 0;
    glfwGetWindowSize(window, &win_w, &win_h);
    glfwGetFramebufferSize(window, &fb_w0, &fb_h0);
    float cs_x = 1.0f, cs_y = 1.0f;
    glfwGetWindowContentScale(window, &cs_x, &cs_y);
    (void)cs_y;
    const float fb_ratio = static_cast<float>(fb_w0) / static_cast<float>(std::max(1, win_w));
    pmxui::set_ui_scale(std::clamp(cs_x / std::max(1.0f, fb_ratio), 1.0f, 3.0f));
    // 拿不到可靠 DPI 时（部分 Linux 桌面没有 Xft.dpi）可用环境变量强制缩放。
    bool ui_scale_locked = false;
    if (const char* env = std::getenv("PMX_UI_SCALE")) {
        const float forced = std::strtof(env, nullptr);
        if (forced > 0.0f) {
            pmxui::set_ui_scale(std::clamp(forced, 1.0f, 3.0f));
            ui_scale_locked = true;
        }
    }

    // 默认 1440×900 逻辑尺寸，按 DPI 放大后限制在显示器工作区的 92% 内（4K 放得下）。
    int target_w = static_cast<int>(1440.0f * pmxui::ui_scale());
    int target_h = static_cast<int>(900.0f * pmxui::ui_scale());
    if (GLFWmonitor* monitor = glfwGetPrimaryMonitor()) {
        int mx = 0, my = 0, mw = 0, mh = 0;
        glfwGetMonitorWorkarea(monitor, &mx, &my, &mw, &mh);
        if (mw > 0 && mh > 0) {
            target_w = std::min(target_w, static_cast<int>(static_cast<float>(mw) * 0.92f));
            target_h = std::min(target_h, static_cast<int>(static_cast<float>(mh) * 0.92f));
            glfwSetWindowSize(window, target_w, target_h);
            glfwSetWindowPos(window, mx + (mw - target_w) / 2, my + (mh - target_h) / 2);
        }
    }
    glfwSetWindowSizeLimits(
        window, std::min(target_w, static_cast<int>(760.0f * pmxui::ui_scale())),
        std::min(target_h, static_cast<int>(500.0f * pmxui::ui_scale())), GLFW_DONT_CARE,
        GLFW_DONT_CARE);
#ifdef _WIN32
    g_owner = glfwGetWin32Window(window);  // 文件对话框的属主，保持模态
#endif

    // ---- 独立启动窗
    // 只显示加载卡片本身：无边框、固定大小、居中，Windows 下不额外占用任务栏。
    GLFWwindow* splash = nullptr;
    {
        const int sw = static_cast<int>(460.0f * pmxui::ui_scale());
        const int sh = static_cast<int>(220.0f * pmxui::ui_scale());
        glfwWindowHint(GLFW_VISIBLE, GLFW_FALSE);
        glfwWindowHint(GLFW_DECORATED, GLFW_FALSE);
        glfwWindowHint(GLFW_RESIZABLE, GLFW_FALSE);
        glfwWindowHint(GLFW_FLOATING, GLFW_TRUE);
        // 与主窗口共享上下文：启动窗销毁前主窗口的 GL 资源不受影响。
        splash = glfwCreateWindow(sw, sh, "PmxStudio", nullptr, window);
        if (splash) {
            if (GLFWmonitor* monitor = glfwGetPrimaryMonitor()) {
                int mx = 0, my = 0, mw = 0, mh = 0;
                glfwGetMonitorWorkarea(monitor, &mx, &my, &mw, &mh);
                if (mw > 0 && mh > 0)
                    glfwSetWindowPos(splash, mx + (mw - sw) / 2, my + (mh - sh) / 2);
            }
#ifdef _WIN32
            HWND splash_hwnd = glfwGetWin32Window(splash);
            LONG_PTR ex = GetWindowLongPtrW(splash_hwnd, GWL_EXSTYLE);
            SetWindowLongPtrW(splash_hwnd, GWL_EXSTYLE,
                              (ex | WS_EX_TOOLWINDOW) & ~WS_EX_APPWINDOW);
            // Windows 11 圆角窗口；旧系统不支持时调用失败，忽略即可。
            const int corner = 2;  // DWMWCP_ROUND
            DwmSetWindowAttribute(splash_hwnd, 33 /* DWMWA_WINDOW_CORNER_PREFERENCE */,
                                  &corner, sizeof(corner));
#endif
        } else {
            // 无法创建独立启动窗时退回主窗口内嵌卡片，至少不出现空白窗口。
            glfwShowWindow(window);
        }
    }
    glfwMakeContextCurrent(splash ? splash : window);
    glfwSwapInterval(1);

    const char* missing = glapi::load();
    if (missing && *missing) {
        report_error(std::string("缺少 OpenGL 入口：") + missing);
        if (splash) glfwDestroyWindow(splash);
        glfwDestroyWindow(window);
        glfwTerminate();
        return 1;
    }

    // 用 optional 持有 Viewer：主循环结束后要在 GL 上下文仍有效时显式销毁，
    // 否则渲染器/着色器等成员的 GL 释放会落到 glfwTerminate() 之后（无上下文，
    // Mesa 等实现会直接段错误）。
    std::optional<Viewer> viewer_holder;
    viewer_holder.emplace();
    Viewer& viewer = *viewer_holder;
    glfwSetWindowUserPointer(window, &viewer);
    // 点窗口关闭按钮 / Alt+F4 时若模型有未保存修改，先拦下关闭请求并弹确认框。
    glfwSetWindowCloseCallback(window, [](GLFWwindow* w) {
        auto* v = static_cast<Viewer*>(glfwGetWindowUserPointer(w));
        if (v && (v->dirty || v->motion_dirty_edit || v->camera_motion.dirty)) {
            glfwSetWindowShouldClose(w, GLFW_FALSE);
            v->close_requested = true;
        }
    });

    // 偏好先于模型加载：配置文件里的 last_model 只在没有命令行参数时生效。
    std::string settings_err;
    pmxtheme::load_settings(viewer, &settings_err);

    // ImGui 提前初始化：启动画面要在着色器编译、模型解析之前就能画出来。
    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGui::GetIO().ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;
    // 只有一个检查器窗口，布局由代码按 DPI 决定；持久化 imgui.ini 会在换分辨率/DPI 后
    // 留下旧的像素尺寸，反而把控件挤坏，这里禁用。
    ImGui::GetIO().IniFilename = nullptr;
    pmxtheme::apply_theme(viewer.theme);
    // 视口底色与地面网格跟随主题；用户自定义过的不覆盖。
    pmxtheme::apply_scene_theme(viewer);
    // 默认字体不含中日韩字形，按平台候选列表加载一款系统字体（ImGui 1.92 按需加载字形）。
    {
        static const char* kFonts[] = {
            "C:/Windows/Fonts/msyh.ttc",
            "C:/Windows/Fonts/msyhbd.ttc",
            "C:/Windows/Fonts/simhei.ttf",
            "/System/Library/Fonts/PingFang.ttc",
            "/usr/share/fonts/opentype/noto/NotoSansCJK-Regular.ttc",
            "/usr/share/fonts/truetype/wqy/wqy-microhei.ttc",
        };
        // 按 UTF-8 路径读入内存再注册字体：ImGui 自身会转宽字符，但统一走 fs.hpp
        // 可以覆盖 Windows / MinGW / Linux 的所有路径分支。
        static std::vector<char> font_bytes;  // 必须存活到字体图集销毁
        for (const char* f : kFonts) {
            if (!pmx::path_exists(f)) continue;
            std::ifstream in = pmx::open_ifstream(f);
            if (!in) continue;
            font_bytes.assign(std::istreambuf_iterator<char>(in),
                              std::istreambuf_iterator<char>());
            if (font_bytes.empty()) continue;
            ImFontConfig cfg;
            cfg.FontDataOwnedByAtlas = false;
            if (ImGui::GetIO().Fonts->AddFontFromMemoryTTF(
                    font_bytes.data(), static_cast<int>(font_bytes.size()), 18.0f, &cfg))
                break;
            font_bytes.clear();
        }
    }
    ImGui_ImplGlfw_InitForOpenGL(splash ? splash : window, true);
    ImGui_ImplOpenGL3_Init("#version 460");

    // ---- 启动画面
    // 主窗口此时是隐藏的，只显示独立的小启动窗；着色器编译、PMX 解析、物理构建、
    // 插件扫描都在它背后同步完成，结束后销毁启动窗并显示主窗口。
    const double splash_begin = glfwGetTime();
    GLFWwindow* splash_target = splash ? splash : window;
    bool splash_shown = false;
    auto present_splash = [&](const char* status, float progress) {
        glfwMakeContextCurrent(splash_target);
        if (splash && !splash_shown) {
            // 第一帧即将绘制时才显示启动窗，避免它以空白系统底色先闪一下。
            glfwShowWindow(splash);
            splash_shown = true;
        }
        glfwPollEvents();
        int sw = 0, sh = 0;
        glfwGetFramebufferSize(splash_target, &sw, &sh);
        ImGui_ImplOpenGL3_NewFrame();
        ImGui_ImplGlfw_NewFrame();
        ImGui::NewFrame();

        auto centered = [](const char* text) {
            const float w = ImGui::CalcTextSize(text).x;
            ImGui::SetCursorPosX((ImGui::GetWindowWidth() - w) * 0.5f);
            ImGui::TextUnformatted(text);
        };
        const ImGuiViewport* vp = ImGui::GetMainViewport();
        ImVec2 card_pos = vp->Pos;
        ImVec2 card_size = vp->Size;
        if (splash) {
            // 启动窗本身就等于卡片大小，窗口背景直接铺满整个 framebuffer。
            ImGui::SetNextWindowPos(card_pos, ImGuiCond_Always);
        } else {
            // 独立启动窗创建失败时退回主窗口中央的圆角卡片。
            card_size = ImVec2(pmxui::scale(460.0f), pmxui::scale(220.0f));
            ImGui::SetNextWindowPos(vp->GetCenter(), ImGuiCond_Always,
                                    ImVec2(0.5f, 0.5f));
        }
        ImGui::SetNextWindowSize(card_size, ImGuiCond_Always);
        ImGui::PushStyleVar(ImGuiStyleVar_WindowRounding,
                            splash ? 0.0f : pmxui::scale(12.0f));
        ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 0.0f);
        ImGui::Begin("##startup_splash", nullptr,
                     ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoSavedSettings |
                         ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoResize |
                         ImGuiWindowFlags_NoNav |
                         ImGuiWindowFlags_NoBringToFrontOnFocus);
        // 内容块约 128 逻辑像素高，整体在卡片内垂直居中。
        const float block_h = pmxui::scale(128.0f);
        ImGui::SetCursorPosY(
            std::max(pmxui::scale(12.0f), (card_size.y - block_h) * 0.5f));
        ImGui::PushStyleColor(ImGuiCol_Text, pmxtheme::accent());
        ImGui::PushFont(nullptr, 32.0f);
        centered("PmxStudio");
        ImGui::PopFont();
        ImGui::PopStyleColor();
        ImGui::PushFont(nullptr, 14.0f);
        centered("PMX 模型查看与出片工具  v" PMXSTUDIO_VERSION);
        ImGui::PopFont();
        ImGui::Dummy(ImVec2(0.0f, pmxui::scale(24.0f)));
        centered(status);
        ImGui::Dummy(ImVec2(0.0f, pmxui::scale(14.0f)));
        ImGui::ProgressBar(progress,
                           ImVec2(ImGui::GetContentRegionAvail().x, pmxui::scale(6.0f)),
                           "");
        ImGui::End();
        ImGui::PopStyleVar(2);

        ImGui::Render();
        glViewport(0, 0, sw, sh);
        glClearColor(viewer.bg[0], viewer.bg[1], viewer.bg[2], 1.0f);
        glClear(glc::GL_COLOR_BUFFER_BIT);
        ImGui_ImplOpenGL3_RenderDrawData(ImGui::GetDrawData());
        glfwSwapBuffers(splash_target);
    };

    std::string err;
    present_splash("正在初始化渲染器…", 0.10f);
    glfwMakeContextCurrent(window);
    if (!viewer.renderer.init(&err)) {
        report_error("渲染器初始化失败：" + err);
        if (splash) glfwMakeContextCurrent(splash);
        ImGui_ImplOpenGL3_Shutdown();
        ImGui_ImplGlfw_Shutdown();
        ImGui::DestroyContext();
        if (splash) {
            glfwMakeContextCurrent(window);
            glfwDestroyWindow(splash);
        }
        glfwDestroyWindow(window);
        glfwTerminate();
        return 1;
    }

    std::string initial = viewer.model_path;
    // 命令行选项：--api 启动 Agent API，--api-port N（或 --api-port=N）指定端口，
    // --no-plugins 跳过插件加载；其余非选项参数视为模型路径。
    bool api_enabled = false;
    bool plugins_enabled = true;
    int api_port = 8422;
    std::string initial_arg;
    for (std::size_t i = 1; i < args.size(); ++i) {
        const std::string& arg = args[i];
        if (arg == "--api") {
            api_enabled = true;
        } else if (arg == "--api-port") {
            if (i + 1 < args.size()) api_port = std::atoi(args[++i].c_str());
        } else if (arg.rfind("--api-port=", 0) == 0) {
            api_port = std::atoi(arg.c_str() + std::strlen("--api-port="));
        } else if (arg == "--no-plugins") {
            plugins_enabled = false;
        } else if (arg.size() > 1 && arg[0] == '-') {
            // 未知选项忽略。
        } else if (initial_arg.empty()) {
            initial_arg = arg;
        }
    }
    if (!initial_arg.empty()) initial = initial_arg;
    if (initial.empty()) initial = "tests/test_model.pmx";
    present_splash("正在加载模型…", 0.35f);
    glfwMakeContextCurrent(window);
    if (!viewer.load_model(initial, &err)) {
        viewer.model_path = initial;
        viewer.error = err;
    }
    viewer.fps_time = glfwGetTime();

    // 插件宿主：命令通过 host->invoke 调用与 Agent API 相同的内置命令。
    PluginManager plugins;
    plugins.set_host_invoke(
        [&viewer](const std::string& method, const std::string& params_json,
                  std::string& result_json, std::string& error) {
            pmx::JsonValue params;
            try {
                params = params_json.empty() ? pmx::json_object() : pmx::parse_json(params_json);
            } catch (const pmx::ParseError& parse_error) {
                error = std::string("参数 JSON 解析失败：") + parse_error.message;
                return false;
            }
            pmx::JsonValue result;
            if (!api_execute(viewer, method, params, result, error)) return false;
            result_json = pmx::json_dump(result);
            return true;
        });
    if (plugins_enabled) {
        present_splash("正在扫描插件…", 0.75f);
        const int count = plugins.load_all();
        if (count > 0)
            std::fprintf(stderr, "PmxStudio: 已加载 %d 个插件\n", count);
    }

    // Agent API：本地 JSON-RPC，插件命令也通过同一张表分发。
    ApiServer api;
    api.set_plugin_hooks(
        [&plugins]() { return plugins.describe(); },
        [&plugins](const std::string& method, const std::string& params_json,
                   std::string& result_json, std::string& error) {
            return plugins.invoke(method, params_json, result_json, error);
        });
    if (api_enabled) {
        present_splash("正在启动 Agent API…", 0.90f);
        std::string api_error;
        if (!api.start(api_port, &api_error)) {
            viewer.error = api_error;
            std::fprintf(stderr, "PmxStudio: 启动 Agent API 失败：%s\n", api_error.c_str());
        } else {
            std::printf("PmxStudio Agent API: 127.0.0.1:%d\n", api.port());
            std::fflush(stdout);
        }
    }

    // 加载完成后至少让启动画面停留 0.4 秒，避免小模型一闪而过。
    present_splash("正在准备界面…", 1.0f);
    while (glfwGetTime() - splash_begin < 0.4) {
        glfwWaitEventsTimeout(0.02);
        present_splash("正在准备界面…", 1.0f);
    }

    if (splash) {
        // 启动窗的 ImGui 后台对象属于它自己的上下文：先在那里释放，再切回主窗口重建。
        // 主窗口此时仍隐藏，等首帧真正画完（含贴图懒加载）后再显示并销毁启动窗，
        // 避免中间露出一块还没绘制的黑/白窗口。
        glfwMakeContextCurrent(splash);
        ImGui_ImplOpenGL3_Shutdown();
        ImGui_ImplGlfw_Shutdown();
        glfwMakeContextCurrent(window);
        ImGui_ImplGlfw_InitForOpenGL(window, true);
        ImGui_ImplOpenGL3_Init("#version 460");
    } else {
        glfwShowWindow(window);
    }

    while (!glfwWindowShouldClose(window)) {
        glfwPollEvents();

        // Agent API：在帧首执行外部请求，保证本帧绘制使用最新状态。
        api.poll(viewer);

#ifdef _WIN32
        // 首帧或切换主题时把原生标题栏同步成深色 / 浅色。
        static std::string last_theme;
        if (viewer.theme != last_theme) {
            apply_native_title_bar(window, viewer.theme != "light");
            last_theme = viewer.theme;
        }
#endif

        // 跨显示器拖动或系统缩放变化时重新计算 UI 缩放；style 只能在帧间修改。
        {
            int ww = 0, wh = 0, fw = 0, fh = 0;
            glfwGetWindowSize(window, &ww, &wh);
            glfwGetFramebufferSize(window, &fw, &fh);
            float sx = 1.0f, sy = 1.0f;
            glfwGetWindowContentScale(window, &sx, &sy);
            (void)wh;
            (void)fh;
            (void)sy;
            const float ratio = static_cast<float>(fw) / static_cast<float>(std::max(1, ww));
            const float next = std::clamp(sx / std::max(1.0f, ratio), 1.0f, 3.0f);
            if (!ui_scale_locked && std::fabs(next - pmxui::ui_scale()) > 0.01f) {
                pmxui::set_ui_scale(next);
                pmxtheme::apply_theme(viewer.theme);
            }
        }

        int fb_w = 0, fb_h = 0;
        glfwGetFramebufferSize(window, &fb_w, &fb_h);

        ImGui_ImplOpenGL3_NewFrame();
        ImGui_ImplGlfw_NewFrame();
        ImGui::NewFrame();

        viewer.handle_shortcuts();
        viewer.handle_input(window, fb_w, fb_h);
        pmx::ProfileTimer frame_timer(pmx::ProfileScope::Frame);
        const float motion_before = viewer.motion_frame;
        viewer.update_motion(ImGui::GetIO().DeltaTime);
        if (pmx::modules().audio) viewer.sync_audio();

        // 物理按动画时间推进：播放时跟动作帧差同步，暂停时按真实时间自然下垂。
        // 拖帧 / 回绕会造成大跳变，此时只清累加器不做追帧，避免布料被甩飞。
        float physics_dt = ImGui::GetIO().DeltaTime;
        bool physics_seek = false;
        if (viewer.motion_playing) {
            const float delta_frames = viewer.motion_frame - motion_before;
            if (delta_frames > 0.0f && delta_frames <= 2.0f) {
                physics_dt = delta_frames / 30.0f;
            } else if (delta_frames != 0.0f) {
                physics_seek = true;
            }
        }

        try {
            if (viewer.pose) {
                if (viewer.morph_dirty) viewer.apply_morphs();
                else viewer.pose->apply(&viewer.morph_weights);
                // IK 与物理只在预览模式求值：编辑模式（PmxEditor 的 PmxView）只画模型
                // 原始姿态，姿态覆盖与物理回写都不会混进数据编辑视图。
                if (viewer.preview_mode) {
                    // 只在新姿态输入后解一次 IK。静止时每帧重解会在上一帧结果上继续
                    // 微调（CCD 未精确收敛 + 没有 VMD 重置 base_rot），膝盖会持续抖动。
                    if (viewer.ik_dirty) {
                        pmx::ProfileTimer ik_timer(pmx::ProfileScope::Ik);
                        viewer.pose->solve_ik();
                        viewer.ik_dirty = false;
                    }
#ifdef PMX_ENABLE_PHYSICS
                    if (viewer.physics_ptr && viewer.physics_ptr->enabled &&
                        !viewer.export_job.active) {
                        pmx::ProfileTimer physics_timer(pmx::ProfileScope::Physics);
                        // 手动拖骨骼时只跑一个子步，让反馈跟手而不是追帧。
                        const bool dragging = viewer.drag_mode == Viewer::DRAG_MOVE ||
                                              viewer.drag_mode == Viewer::DRAG_ROTATE;
                        viewer.physics_ptr->set_max_substeps(dragging ? 1 : 10);
                        if (physics_seek) viewer.physics_ptr->reset_accumulator();
                        viewer.physics_ptr->advance(*viewer.pose, physics_dt,
                                                    &viewer.morph_weights);
                    }
#endif
                }
                viewer.pose->world();
                // 附件自带骨骼/物理在主姿态之后求值，并把蒙皮结果写回附件段顶点。
                // 与主物理一致：跳帧时仍按当前帧间隔推进，只是不追之前的累积时间。
                if (!viewer.export_job.active)
                    viewer.update_accessory_frame(physics_dt);
            }
            // 多模型场景：额外模型各自求值（静止姿态 + 物理）；导出时由导出循环推进。
            if (!viewer.export_job.active) viewer.update_scene_models(physics_dt);

            {
                pmx::ProfileTimer skin_timer(pmx::ProfileScope::Skin);
                viewer.draw_scene(fb_w, fb_h);
            }
        } catch (const std::exception& e) {
            // 渲染/物理异常不能冒出主循环：Windows 静态 CRT 下未捕获异常会以
            // 0xC0000409 直接终止进程（用户看到的就是「加载后闪退」）。
            // 这里记录原因并释放模型，避免每帧重复抛异常，界面仍可操作。
            append_crash_log("render 异常：");
            append_crash_log(e.what());
            viewer.status = std::string("渲染失败：") + e.what();
            viewer.renderer.release_model();
            viewer.pose.reset();
            viewer.clear_scene_models();
        } catch (...) {
            append_crash_log("render 异常：未知类型");
            viewer.status = "渲染失败：未知异常";
            viewer.renderer.release_model();
            viewer.pose.reset();
            viewer.clear_scene_models();
        }
        {
            pmx::ProfileTimer ui_timer(pmx::ProfileScope::Ui);
            viewer.draw_ui();
            if (pmx::modules().timeline)
                draw_timeline_panel(viewer);  // 底部 dope sheet，盖在视口下缘
            viewer.draw_close_confirm();
            viewer.draw_pick_choices();  // 双击候选框画在最上层
            export_job_draw(viewer);     // 导出进度窗
        }
        export_job_tick(viewer);
        pmx::Profiler::instance().tick();

        static std::string last_title;
        const std::string title = viewer.window_title();
        if (title != last_title) {
            glfwSetWindowTitle(window, title.c_str());
            last_title = title;
        }

        ImGui::Render();
        ImGui_ImplOpenGL3_RenderDrawData(ImGui::GetDrawData());
        glfwSwapBuffers(window);

        if (splash) {
            // 主窗口首帧已经画好，这时才销毁启动窗并显示主窗口，中间不会闪黑。
            glfwDestroyWindow(splash);
            splash = nullptr;
            glfwShowWindow(window);
            glfwFocusWindow(window);
        }

        ++viewer.frames;
        const double now = glfwGetTime();
        if (now - viewer.fps_time >= 0.5) {
            viewer.fps = static_cast<float>(viewer.frames / (now - viewer.fps_time));
            viewer.frames = 0;
            viewer.fps_time = now;
        }
    }

    pmxtheme::save_settings(viewer);
    api.stop();
    plugins.unload_all();
    ImGui_ImplOpenGL3_Shutdown();
    ImGui_ImplGlfw_Shutdown();
    ImGui::DestroyContext();
    // 趁 GL 上下文还在，销毁整个 Viewer（含场景模型与所有渲染器对象）。
    glfwSetWindowUserPointer(window, nullptr);
    viewer_holder.reset();
    glfwDestroyWindow(window);
    glfwTerminate();
    return 0;
}

#ifdef _WIN32
// Windows 下以 GUI 子系统链接（无控制台窗口），入口是 WinMain。
// CRT 在本子系统下不提供可靠的 argc/argv，用 pmx::utf8_args 重新解析宽字符命令行。
extern "C" int WINAPI WinMain(HINSTANCE, HINSTANCE, LPSTR, int) {
    return run_viewer(pmx::utf8_args(0, nullptr));
}
#else
int main(int argc, char** argv) { return run_viewer(pmx::utf8_args(argc, argv)); }
#endif
