#ifndef QUANDONG_S3_DEV_4G_NAVIGATION_UI_H_
#define QUANDONG_S3_DEV_4G_NAVIGATION_UI_H_

#include "cat_ui_theme.h"
#include "nav_snapshot.h"

#include <functional>
#include <memory>
#include <string>

// 全屏高德导航覆盖页（320x240 横屏，深色导航卡片）。
// 所有 LVGL 操作都在自己的 lv_timer 里进行：从 NavMqttService 拉取线程安全的
// 快照，决定自动显示 / 自动隐藏；网络回调不直接触碰 LVGL。
class NavigationUi {
public:
    struct Callbacks {
        std::function<bool()> is_blocked;      // 其它覆盖页（设置 / 余额 / 账单）正在显示
        std::function<void()> on_request_show; // 自动显示请求（由显示层切页）
        std::function<void()> on_request_hide; // 自动隐藏 / 关闭按钮请求
    };

    NavigationUi(Display* display, Callbacks callbacks);
    ~NavigationUi();

    NavigationUi(const NavigationUi&) = delete;
    NavigationUi& operator=(const NavigationUi&) = delete;

    // 由显示层在持有 LVGL 锁时调用；manual=true 表示手动打开，保持到用户关闭。
    void Show(bool manual);
    void Hide();
    bool IsVisible() const { return visible_; }
    // 隐藏并抑制本次导航会话的自动弹出（MCP hide 用）
    void Dismiss();
    void RefreshTheme();

private:
    static constexpr int kArrowLines = 3;
    static constexpr int kMaxArrowPoints = 16;
    static constexpr int kMaxLanes = 8;

    void EnsureBuilt();
    void BuildRoot();
    void BuildHeader();
    void BuildContent();
    void BuildManeuverCard();
    void BuildSpeedCard();
    void BuildTrafficLightCard();
    void BuildLanes();
    void BuildRemainingCard();
    void BuildBanner();
    void BuildCloseButton();
    void BuildArrow();

    void Tick();
    void RefreshFromService(bool force);
    void ApplyContent(const navigation::NavData& data);
    void ApplyArrow(const std::string& maneuver);
    void UpdateLanes(const navigation::NavData& data);
    void UpdateTrafficLight(const navigation::TrafficLightInfo& tl);

    static void OnUiTimer(lv_timer_t* timer);
    static void OnCloseClicked(lv_event_t* event);

    Display* display_ = nullptr;
    Callbacks callbacks_;

    lv_obj_t* root_ = nullptr;
    lv_obj_t* title_label_ = nullptr;
    lv_obj_t* test_badge_ = nullptr;
    lv_obj_t* close_button_ = nullptr;
    lv_obj_t* close_icon_ = nullptr;

    lv_obj_t* content_ = nullptr;

    lv_obj_t* maneuver_card_ = nullptr;
    lv_obj_t* arrow_box_ = nullptr;
    lv_obj_t* arrow_lines_[kArrowLines] = {};
    lv_point_precise_t arrow_points_[kArrowLines][kMaxArrowPoints] = {};
    lv_obj_t* arrow_question_ = nullptr;
    std::string rendered_maneuver_;
    bool arrow_rendered_ = false;

    lv_obj_t* distance_label_ = nullptr;
    lv_obj_t* next_road_label_ = nullptr;
    lv_obj_t* road_label_ = nullptr;

    lv_obj_t* speed_card_ = nullptr;
    lv_obj_t* speed_label_ = nullptr;
    lv_obj_t* speed_unit_ = nullptr;

    lv_obj_t* traffic_card_ = nullptr;
    lv_obj_t* traffic_dot_ = nullptr;
    lv_obj_t* traffic_count_label_ = nullptr;

    lv_obj_t* lanes_row_ = nullptr;
    lv_obj_t* lane_boxes_[kMaxLanes] = {};
    lv_obj_t* lane_labels_[kMaxLanes] = {};

    lv_obj_t* remaining_card_ = nullptr;
    lv_obj_t* remain_dist_label_ = nullptr;
    lv_obj_t* remain_time_label_ = nullptr;
    lv_obj_t* remain_lights_label_ = nullptr;

    lv_obj_t* banner_ = nullptr;
    lv_obj_t* banner_icon_ = nullptr;
    lv_obj_t* banner_text_ = nullptr;

    lv_timer_t* timer_ = nullptr;

    bool visible_ = false;
    bool manual_hold_ = false;
    bool dismissed_ = false;
    int64_t inactive_since_us_ = 0;

    // 渲染缓存：状态没变就不重复设置文案 / 样式
    bool render_valid_ = false;
    uint32_t rendered_snapshot_rev_ = 0;
    uint32_t rendered_status_rev_ = 0;
    bool rendered_active_ = false;
    bool rendered_has_snapshot_ = false;
    bool rendered_stale_ = false;
    bool rendered_offline_ = false;
    bool rendered_idle_ = false;
};

#endif  // QUANDONG_S3_DEV_4G_NAVIGATION_UI_H_
