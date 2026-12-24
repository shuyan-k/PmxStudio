// 查看器共享状态：模型、姿态、渲染、撤销栈与检查器选择。
#pragma once

#include <array>
#include <deque>
#include <functional>
#include <memory>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "app/camera.hpp"
#include "app/export_job.hpp"
#include "app/timeline.hpp"
#include "core/audio.hpp"
#include "core/bone_category.hpp"
#include "core/morph.hpp"
#include "core/pmx.hpp"
#include "core/pose.hpp"
#include "core/skinning.hpp"
#include "core/vmd.hpp"
#include "gpu/renderer.hpp"
#ifdef PMX_ENABLE_PHYSICS
#include "physics/physics.hpp"
#endif

// 资源管理器文件对话框（Windows 专用，其他平台返回空路径）。
struct GLFWwindow;
extern const wchar_t* kPmxFilter;
extern const wchar_t* kVpdFilter;
extern const wchar_t* kVmdFilter;
std::string pick_open_file(const wchar_t* filter, const wchar_t* title);
// 支持多选的文件对话框（Windows 专用，其他平台返回空）。
std::vector<std::string> pick_open_files(const wchar_t* filter, const wchar_t* title);
std::string pick_save_file(const wchar_t* filter, const wchar_t* title,
                           const std::string& default_path, const wchar_t* def_ext);

// 检查器里的当前选择；骨骼/刚体/关节会同步到视口高亮。
enum class SelKind { None, Bone, Material, Morph, Rigid, Joint, Soft, Frame, Vertex, Face };

struct DocSelection {
    SelKind kind = SelKind::None;
    int index = -1;
};

// 多模型场景里额外导入的 PMX：各自拥有姿态 / 物理 / 渲染器与摆放，
// 与主模型的编辑数据完全隔离（不进撤销栈、不参与拾取与保存）。
struct SceneModel {
    pmx::Model base;   // 原始坐标；摆放变化时以它为源重建
    pmx::Model model;  // 已应用摆放的副本
    std::unique_ptr<pmx::Pose> pose;
    std::unique_ptr<pmx::SceneRenderer> renderer;
#ifdef PMX_ENABLE_PHYSICS
    std::unique_ptr<pmx::Physics> physics;
#endif
    std::string path;
    std::string name;
    bool visible = true;
    float pos[3] = {0.0f, 0.0f, 0.0f};
    float yaw = 0.0f;  // 绕 Y 轴旋转，角度制
    float scale = 1.0f;
    bool physics_active = false;  // 物理当前是否为启用状态
};

struct Viewer {
    pmx::Model model;
    std::unique_ptr<pmx::Pose> pose;
    pmx::SceneRenderer renderer;
    pmx::OrbitCamera camera;
    pmx::RenderSettings settings;
    pmx::Selection selection;
#ifdef PMX_ENABLE_PHYSICS
    pmx::Physics physics;
    pmx::Physics* physics_ptr = &physics;
#else
    pmx::Physics* physics_ptr = nullptr;
#endif

    pmx::MorphWeights morph_weights;
    std::vector<float> morph_values;
    bool morph_dirty = true;

    // ---------------------------------------------------------- 附件模型
    // 单独加载的 PMX（如头部挂饰）：几何合并进渲染用的 render_model，
    // 全部顶点 100% 绑定到主模型的一个骨骼上跟随运动；
    // 附件自己的骨骼/物理在独立运行时里演算后再写回渲染顶点，
    // 不参与编辑、拾取与保存，随主模型重新加载而清空。
    pmx::Model accessory;       // 运行时副本（已按 accessory_scale 缩放）
    pmx::Model accessory_base;  // 加载进来的原始模型
    pmx::Model render_model;    // 主模型 + 附件几何（仅加载附件时使用）
    std::string accessory_path;
    bool accessory_loaded = false;
    int accessory_bone = -1;                  // 锚点骨骼（主模型）
    float accessory_pos[3] = {0.0f, 0.0f, 0.0f};
    float accessory_rot[3] = {0.0f, 0.0f, 0.0f};  // 欧拉角，角度制
    float accessory_scale = 1.0f;
    std::size_t accessory_vertex_base = 0;    // 附件顶点在 render_model 中的起点
    std::unique_ptr<pmx::Pose> accessory_pose;
    std::unique_ptr<pmx::SkinDeformer> accessory_skin;
#ifdef PMX_ENABLE_PHYSICS
    std::unique_ptr<pmx::Physics> accessory_physics;
#endif
    bool accessory_reset = false;          // 下一帧把附件物理摆到当前姿态
    bool accessory_physics_active = false;  // 本帧附件是否参与了物理演算
    std::vector<pmx::Vec3> accessory_skin_pos;
    std::vector<pmx::Vec3> accessory_skin_nrm;

    // 渲染器实际使用的模型：有附件时是合并模型，否则就是主模型。
    const pmx::Model& active_model() const { return accessory_loaded ? render_model : model; }
    bool load_accessory(const std::string& path, std::string* err);
    void clear_accessory();
    // 用主模型 + 变换后的附件重建渲染模型（结构变化时调用，不上传 GPU）。
    void rebuild_render_model();
    // 按 accessory_scale 重建附件副本与运行时（骨骼 / 蒙皮 / 物理）。
    void rebuild_accessory_scaled();
    // 每帧在主姿态求值后更新附件：自带骨骼 + 物理 → 蒙皮 → 只回传附件段。
    void update_accessory_frame(float dt);
    // 拖动变换时只更新附件段顶点并局部回传，避免整模型重建 / 贴图重载。
    void update_accessory_transform();
    // 重建后重新上传，用于加载 / 移除附件、切换锚点骨骼。
    void apply_accessory_structure();
    int default_accessory_bone() const;

    // ---------------------------------------------------------- 多模型场景
    // 额外导入的 PMX：每个模型有独立的姿态、物理与渲染资源，可分别摆放、
    // 隐藏、移除；它们只做展示，不参与主模型的编辑、拾取与保存。
    // 用 deque 保证追加时已有元素的地址稳定（Pose / Physics 持有模型引用）。
    std::deque<SceneModel> scene_models;
    // 加载额外 PMX 到场景末尾；失败返回 false 并写入 err。
    bool add_scene_model(const std::string& path, std::string* err);
    void remove_scene_model(int index);
    void clear_scene_models();
    // 重新应用摆放（缩放 / 绕 Y 轴旋转 / 平移）并重建渲染与物理资源。
    bool rebuild_scene_model(int index, std::string* err);
    // 每帧求值：静止姿态 + 物理（跟随全局物理开关与重力参数）。
    void update_scene_models(float dt);
    // 在同一目标上追加绘制所有可见的场景模型：不清屏、不画网格与叠加层，
    // 但保留各自的阴影 pass，让每个模型都投地面阴影。
    void render_scene_models(const pmx::RenderSettings& base, const pmx::Mat4& view,
                             const pmx::Mat4& proj, int width, int height);

    std::string model_path;
    std::string vpd_path;
    std::string vmd_path;
    std::string status = "未加载模型";
    std::string error;
    bool dirty = false;

    bool show_mesh = true;
    bool show_bones = true;
    bool show_rigid = true;
    bool show_joints = true;

    // 骨骼显示分类：每根骨骼的分类、手动覆盖标记，以及各分类的显示开关。
    std::vector<pmx::BoneCategory> bone_category;
    std::vector<std::uint8_t> bone_category_manual;
    std::vector<std::uint8_t> bone_visible;  // 1 显示 / 0 隐藏，供渲染与拾取
    std::array<bool, pmx::kBoneCategoryCount> bone_category_visible = [] {
        std::array<bool, pmx::kBoneCategoryCount> flags{};
        flags.fill(true);
        return flags;
    }();
    bool use_gpu = true;
    bool wireframe = false;
    bool grid = true;
    bool outline = true;
    // 忽略材质透明度：把 alpha=0 的层当作不透明显示（默认关闭，alpha=0 即隐藏）。
    bool preview_alpha = false;
    float bone_alpha = 0.85f;
    float rigid_alpha = 0.55f;
    float joint_alpha = 0.75f;
    float toon = 1.0f;
    float rim = 0.18f;
    // 卡通明暗分界的过渡宽度：越小越接近 MMD 的硬边。
    float toon_edge = 0.12f;
    float bg[3] = {0.13f, 0.14f, 0.16f};
    // 背景 / 地面网格颜色默认跟随主题；用户改过颜色后不再被主题覆盖。
    bool bg_custom = false;
    float bg_brightness = 1.0f;
    float model_brightness = 1.0f;
    float grid_minor[3] = {0.30f, 0.31f, 0.34f};
    float grid_major[3] = {0.42f, 0.43f, 0.47f};
    float grid_axis_x[3] = {0.75f, 0.45f, 0.45f};
    float grid_axis_z[3] = {0.45f, 0.55f, 0.80f};
    bool grid_custom = false;
    // 灯光：light 指向光源（MMD 照明面板的 X/Y/Z），颜色 × 强度作用在直射光上，
    // ambient 乘在暗部（MMD 的「環境色」）。都只影响视图与渲染输出。
    float light[3] = {0.35f, 0.72f, 0.45f};
    float light_color[3] = {1.0f, 1.0f, 1.0f};
    float light_intensity = 1.0f;
    float ambient[3] = {1.0f, 1.0f, 1.0f};
    bool show_light = true;
    // 方向光阴影：深度贴图 + 3×3 PCF，地面用 shadow catcher 接收投影。
    bool shadows = true;
    float shadow_strength = 0.65f;
    float shadow_softness = 1.0f;
    bool shadow_ground = true;

    // 内置插件「材质扩展」：法线 / 金属度贴图，默认关闭。
    // PMX 没有这些通道，按漫反射贴图名的 _normal / _orm / _metallic 约定配对。
    bool material_ext = false;
    float normal_strength = 1.0f;
    bool normal_auto = true;

    // 接触式肉体变形：自接触凹陷 + 周边隆起。GPU 路径默认开启，
    // 不可用（着色器编译失败 / 无上下文）时自动回退 CPU 多线程。
    // 暂时停用：目前效果未达预期，代码与求解器保留，后续完善后再开放。
    // 改回 true 即可恢复「肉体」面板入口与求解（含 API / 烘焙）。
    static constexpr bool kFleshEnabled = false;
    bool flesh = false;
    bool flesh_gpu = true;
    // 渲染器反馈：GPU 肉体是否可用 / 本帧是否真的走了 GPU。
    bool flesh_gpu_available = false;
    bool flesh_gpu_active = false;
    float flesh_range = 0.012f;
    float flesh_dent = 0.60f;
    float flesh_bulge = 1.0f;
    float flesh_width = 3.0f;
    float flesh_firmness = 0.0f;
    int flesh_region_bone = -1;
    float flesh_region_firmness = 0.7f;
    // Corner Taper：折痕闭合端回收隆起。
    float flesh_taper = 0.55f;
    float flesh_taper_reach = 0.70f;
    float flesh_taper_falloff = 1.0f;
    // 外部碰撞体：随骨骼运动，按各自硬度压入肉体。
    std::vector<pmx::FleshColliderSpec> flesh_colliders;
    bool flesh_colliders_visible = true;
    // 烘焙缓存 + Smooth Pops。
    bool flesh_cache = false;
    float flesh_smooth = 0.5f;
    bool flesh_bake_active = false;
    int flesh_bake_next = 0;
    int flesh_bake_end = 0;
    float flesh_bake_saved_frame = 0.0f;
    bool flesh_bake_saved_playing = false;

    // VMD 模型动作（骨骼 / 形态 / IK）：导入后按 30 fps 时间轴播放；暂停时保留当前帧姿态。
    // 同一文件里的相机帧不放在这里，导入时拆进 camera_motion。
    std::unique_ptr<pmx::VmdMotion> motion;
    pmx::VmdBinding motion_binding;
    // 叠加到当前模型动作里的 VMD 文件列表（按导入顺序，后导入的同名轨道覆盖先导入的）。
    std::vector<std::string> motion_sources;
    float motion_frame = 0.0f;
    float motion_speed = 1.0f;
    bool motion_playing = false;
    bool motion_loop = true;
    bool motion_dirty = false;  // 帧号变化，下一帧需要重新写入姿态
    // 手动摆过姿态的骨骼：播放时只取消这些骨骼的动作，其余骨骼继续受 VMD 驱动。
    std::unordered_set<int> motion_muted_bones;
    std::unordered_map<int, pmx::Quat> motion_muted_rot;
    std::unordered_map<int, pmx::Vec3> motion_muted_trans;
    // 手动旋转 IK 链内的骨骼时临时关闭的 IK 链（控制器本身除外），
    // 避免 IK 把被旋转骨骼的原点又拉回去。
    std::unordered_set<int> manual_ik_mutes;

    // 模型动作（骨骼 / 形态 / IK）是否有未保存的编辑；相机动作见 camera_motion.dirty。
    bool motion_dirty_edit = false;

    // 时间线：预览模式下的关键帧编辑状态。未载入 clip 时退回 motion 播放。
    TimelineState timeline;

    // 场景相机可视化：机位线框 + 取景锥；相机视角只看相机动作。
    bool camera_gizmo = true;
    bool camera_view = false;
    pmx::OrbitCamera camera_before_view;

    // 相机动作：独立于模型动作（timeline.clip）的机位关键帧。
    // 与模型动作共用播放头，但导入 / 保存 / 清除互不影响。
    struct CameraMotion {
        pmx::CameraTrack track;
        std::string source;
        bool dirty = false;  // 有未保存的相机编辑（与模型动作的 dirty 分开）
        bool loaded() const { return !track.empty(); }
        int max_frame() const { return track.max_frame(); }
    };
    CameraMotion camera_motion;

    // ---------------------------------------------------------- 输出 / 音频
    struct OutputSettings {
        int width = 1920;
        int height = 1080;
        // 渲染分辨率 = 宽高 × 倍数，同时作为 MSAA 采样数；2 在 1080p 输出时
        // 等于按 4K 原生渲染，边缘和贴图细节明显比 1 干净。
        int supersample = 2;
        int begin = 0;
        int end = 120;
        int step = 1;
        int crf = 18;
        std::string directory;
        std::string video_path;
    };
    OutputSettings output;
    std::unique_ptr<pmx::AudioTrack> audio;
    std::string audio_path;
    float audio_offset = 0.0f;  // 音频与动作的偏移校准（秒）
    ExportJob export_job;

    bool physics_enabled = false;
    float gravity = -9.8f;
    int iterations = 30;
    bool ground = true;
    std::string theme = "dark";

    // 编辑模式：可修改模型（骨骼 / 材质 / 形态定义 / 物理刚体等）。
    // 预览模式：模型数据只读，只保留视角、物理、动作（VMD）与形态控制，
    // 与 PmxEditor 的预览窗口一致。
    // 默认进入预览模式：打开模型即可直接播放动作 / 演算，不误改模型数据。
    bool preview_mode = true;
    // 预览模式下姿态输入（动作帧 / 形态 / 切换模式）变化后需要重解一次 IK。
    // 静止时不能每帧重解：没有 VMD 每帧重置 base_rot 时，CCD 会在上一帧结果
    // 上继续微调，膝关节等处出现持续的小幅抖动。
    bool ik_dirty = true;
    void set_preview_mode(bool preview);

    // 关闭请求（窗口 X / Alt+F4 / 菜单「退出」）：有未保存修改时先弹确认框。
    bool close_requested = false;
    // 保存当前模型；路径为空或 always_ask 时弹文件对话框。取消 / 失败返回 false。
    bool save_model_dialog(bool always_ask);
    // 保存模型动作 VMD（骨骼 / 形态，不含相机帧）。成功会清掉 motion_dirty_edit。
    bool save_motion_dialog();
    void draw_close_confirm();

    double fps_time = 0.0;
    float fps = 0.0f;
    int frames = 0;

    // 检查器选择（骨骼/刚体/关节同时驱动视口选中）。
    DocSelection sel;

    // 视口双击选中后，把对应面板切到前台并把列表滚到该行。
    // 标签切换要等下一帧 TabBarLayout 才生效，所以 reveal_tab 保持两帧。
    const char* reveal_tab = nullptr;
    int reveal_frames = 0;
    bool reveal_selection = false;

    // 骨骼/刚体/关节被整体隐藏时，双击选中的对象临时显示并高亮；
    // 取消选择后恢复隐藏。
    bool focus_overlay = false;

    // Ctrl+F：打开「检索」工具窗口并把输入焦点放进搜索框。
    bool focus_preview_search = false;

    // 菜单打开的工具窗口（不再占用检查器页签）。默认全部关闭。
    bool show_search_window = false;
    bool show_scene_window = false;
    bool show_camera_window = false;
    bool show_light_window = false;
    bool show_bake_window = false;
    bool show_output_window = false;
    bool show_flesh_window = false;
    bool show_settings_window = false;

    // 双击落点附近有多个可选中对象时，在鼠标旁列出候选让用户点选。
    std::vector<pmx::Selection> pick_choices;
    float pick_choice_pos[2] = {0.0f, 0.0f};
    int pick_choice_frame = -1;  // 打开那一帧不再判定「点击外部关闭」

    // 视口拖动状态：未选中骨骼时左键只旋转视角，选中后左键位移 / 右键旋转。
    enum DragMode { DRAG_NONE, DRAG_ORBIT, DRAG_PAN, DRAG_MOVE, DRAG_ROTATE };
    DragMode drag_mode = DRAG_NONE;
    int drag_bone = -1;
    // 本次按下是否已经真正产生位移 / 旋转（单纯点击不应取消骨骼的动作）。
    bool drag_moved = false;

    // 撤销条目：整模型快照 + 姿态/形态；has_model=false 时是轻量姿态条目。
    struct PoseEntry {
        std::vector<pmx::Quat> base_rot;
        std::vector<pmx::Vec3> base_trans;
        std::unordered_map<int, pmx::Quat> ov_rot;
        std::unordered_map<int, pmx::Vec3> ov_trans;
        // 手动摆姿时临时关闭的 IK 链也要随撤销一起回滚，否则撤销后腿仍然不受 IK 控制。
        std::unordered_map<int, bool> ik_enabled;
        pmx::MorphWeights weights;
        std::vector<float> values;
    };
    struct UndoEntry {
        std::string label;
        bool has_model = false;
        pmx::Model model;
        PoseEntry pose;
        // 整模型快照的粗略字节数，用于按内存预算裁剪撤销栈。
        std::size_t bytes = 0;
    };
    std::vector<UndoEntry> undo_stack;
    std::vector<UndoEntry> redo_stack;
    std::string last_coalesce;
    double last_coalesce_time = 0.0;
    bool suppress_undo = false;

    bool load_model(const std::string& path, std::string* err);
    bool apply_vpd_file(const std::string& path, std::string* err);
    // 导入 VMD：文件里的模型动作与相机动作分别落到 timeline / camera_motion。
    // merge=true 且已有模型动作时把轨道叠加到当前动作（同时播放），同名轨道以新文件为准。
    bool load_vmd_file(const std::string& path, std::string* err, bool merge = false);
    // 批量导入 VMD：merge=true 时全部叠加到当前动作；merge=false 时第一个替换、其余叠加。
    bool load_vmd_files(const std::vector<std::string>& paths, std::string* err,
                        bool merge = false);
    // 只导入相机动作（不动模型动作），供「相机」页使用。
    bool load_camera_file(const std::string& path, std::string* err);
    void clear_motion();
    void clear_camera_motion();
    // 保存相机动作（只含相机帧的 VMD）。成功会清掉 camera_motion.dirty。
    bool save_camera_dialog();
    void update_motion(float dt);
    // 音频跟随动作播放：按 motion_frame / 30 + audio_offset 对齐，暂停时停播。
    void sync_audio();
    // 指定帧的相机动作换算成轨道相机；无相机关键帧时返回 false。
    bool camera_motion_orbit_at(double frame, pmx::OrbitCamera& out) const;
    bool camera_motion_orbit(pmx::OrbitCamera& out) const {
        return camera_motion_orbit_at(motion_frame, out);
    }
    // 0 键：进入 / 退出相机视角（保存并恢复原视角）。
    void toggle_camera_view();
    void apply_motion_frame();
    // 相机视角下让相机动作接管视角（只在播放头变化时调用，便于手动调整机位后打帧）。
    void apply_camera_motion();
    // 记住被手动摆过的骨骼：播放时用这里的值覆盖 VMD 轨道。
    void remember_manual_pose(int bone);
    void clear_manual_pose();
    // 手动旋转骨骼 b 时，关闭那些会因为这次旋转而改变目标 / 链接位置的 IK 链。
    void mute_conflicting_ik(int bone);
    void apply_manual_ik_mutes();
    bool save_model(const std::string& path, std::string* err);
    void apply_morphs();
    // 只拷贝肉体相关的渲染参数：面板烘焙与无头 API 共用，避免两处默认值漂移。
    pmx::RenderSettings flesh_render_settings() const;
    // 烘焙单帧肉体：应用该帧动作 / 形态 / IK 后写入渲染器缓存。
    bool bake_flesh_frame(int frame, std::string* err);
    void reset_physics();
    // 播放中的「软复位」：只清速度，不重摆刚体（MMD/Blender 播放时就是这种行为）。
    void settle_physics();
    void draw_ui();
    // 双击候选框：悬浮在鼠标旁，点选后提交选择。
    void draw_pick_choices();
    void handle_input(GLFWwindow* window, int fb_w, int fb_h);
    void handle_shortcuts();
    void draw_scene(int fb_w, int fb_h);
    std::string window_title() const;

    pmx::Selection pick_at(float sx, float sy, int fb_w, int fb_h, int kinds);
    // 落点附近所有可选中对象（按距离升序），双击多于一个时弹候选框。
    std::vector<pmx::Selection> pick_candidates_at(float sx, float sy, int fb_w, int fb_h,
                                                   int kinds);
    // 应用一次拾取结果：选中并联动检查器，NONE 则取消选择。
    void apply_pick(const pmx::Selection& hit);
    const char* bone_drag_block(int index, bool move) const;
    std::string bone_name(int index) const;
    PoseEntry capture_pose() const;
    void restore_pose(const PoseEntry& entry);
    void reset_pose();
    void fit_camera();

    // ---------------------------------------------------------- 撤销 / 编辑
    void push_undo(const std::string& label, const std::string& coalesce = std::string());
    void push_pose_undo(const std::string& label, const std::string& coalesce = std::string());
    // 先压快照，再执行 fn；kind 决定刷新范围（bone/material/morph/physics/
    // physics_live/soft/structure/model）。
    void edit(const std::string& label, const std::function<void(pmx::Model&)>& fn,
              const std::string& kind = "model",
              const std::string& coalesce = std::string());
    // 已自行 push_undo 并直接改完模型时调用：标脏 + 按 kind 刷新。
    void touched(const std::string& kind);
    void undo();
    void redo();
    bool can_undo() const { return !undo_stack.empty(); }
    bool can_redo() const { return !redo_stack.empty(); }
    std::string undo_label() const;
    std::string redo_label() const;
    void mark_dirty() { dirty = true; }
    void clear_dirty() { dirty = false; }

    // 结构变化后重建 Pose / 网格 / 物理；尽量保留姿态、形态、相机与选择。
    void rebuild_runtime(bool geometry, bool skeleton, bool physics_rebuild);
    // 重新按名称分类骨骼（骨骼数量变化时丢弃手动覆盖），并刷新可见性掩码。
    void refresh_bone_categories(bool reset_manual = false);
    void refresh_bone_visibility();
    void set_bone_category(int bone, pmx::BoneCategory category, bool manual);
    void set_bone_category_visible(int category, bool visible);
    void refresh_after_edit(const std::string& kind);
    void select(SelKind kind, int index);
    void clamp_selection();
};
