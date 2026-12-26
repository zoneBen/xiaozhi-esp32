#include "navigation_ui.h"

#include "nav_mqtt.h"

#include <esp_log.h>
#include <esp_timer.h>
#include <material_symbols.h>


#include <algorithm>
#include <cstdio>
#include <initializer_list>
#include <utility>

#define TAG "NavigationUi"

LV_FONT_DECLARE(font_noto_sans_basic_14_1);
LV_FONT_DECLARE(font_noto_sans_basic_30_4);

namespace {

// 深色导航卡片配色：不跟随亮/暗主题翻转，保证车内看一眼就能读清。
constexpr uint32_t kColorBg = 0x0A0F1C;
constexpr uint32_t kColorBgGrad = 0x111827;
constexpr uint32_t kColorCard = 0x151C2C;
constexpr uint32_t kColorCardBorder = 0x263147;
constexpr uint32_t kColorAccentSoft = 0x1E2B4D;
constexpr uint32_t kColorArrow = 0xE2E8F0;
constexpr uint32_t kColorText = 0xF8FAFC;
constexpr uint32_t kColorNextRoad = 0xE5E7EB;
constexpr uint32_t kColorMuted = 0x94A3B8;
constexpr uint32_t kColorWarn = 0xFBBF24;
constexpr uint32_t kColorCloseBg = 0x1F2937;
constexpr uint32_t kColorCloseBorder = 0x374151;
constexpr uint32_t kColorLaneSelected = 0x2563EB;
constexpr uint32_t kColorLaneSelectedBorder = 0x60A5FA;
constexpr uint32_t kColorLaneIdle = 0x0F172A;
constexpr uint32_t kColorLaneBorder = 0x334155;
constexpr uint32_t kColorLaneText = 0x94A3B8;
constexpr uint32_t kColorBannerIdle = 0x334155;
constexpr uint32_t kColorBannerLost = 0xB91C1C;

constexpr uint32_t kUiTickMs = 200;
constexpr int64_t kHideGraceUs = 3LL * 1000 * 1000;

void ShowObj(lv_obj_t* obj) {
    if (obj != nullptr) {
        lv_obj_remove_flag(obj, LV_OBJ_FLAG_HIDDEN);
    }
}

void HideObj(lv_obj_t* obj) {
    if (obj != nullptr) {
        lv_obj_add_flag(obj, LV_OBJ_FLAG_HIDDEN);
    }
}

lv_obj_t* CreateCard(lv_obj_t* parent, int x, int y, int width, int height) {
    lv_obj_t* card = lv_obj_create(parent);
    lv_obj_set_pos(card, x, y);
    lv_obj_set_size(card, width, height);
    lv_obj_set_style_radius(card, 14, 0);
    lv_obj_set_style_bg_color(card, lv_color_hex(kColorCard), 0);
    lv_obj_set_style_bg_opa(card, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(card, 1, 0);
    lv_obj_set_style_border_color(card, lv_color_hex(kColorCardBorder), 0);
    lv_obj_set_style_shadow_width(card, 8, 0);
    lv_obj_set_style_shadow_opa(card, LV_OPA_10, 0);
    lv_obj_set_style_shadow_offset_y(card, 3, 0);
    lv_obj_set_style_pad_all(card, 0, 0);
    lv_obj_set_scrollbar_mode(card, LV_SCROLLBAR_MODE_OFF);
    lv_obj_clear_flag(card, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_remove_flag(card, LV_OBJ_FLAG_CLICKABLE);
    return card;
}

lv_obj_t* CreateLabel(lv_obj_t* parent, const char* text, uint32_t color) {
    lv_obj_t* label = lv_label_create(parent);
    lv_label_set_text(label, text);
    lv_obj_set_style_text_color(label, lv_color_hex(color), 0);
    return label;
}

void SetupEllipsisLabel(lv_obj_t* label, int width) {
    lv_obj_set_width(label, width);
    lv_label_set_long_mode(label, LV_LABEL_LONG_MODE_DOTS);
}

bool IsAsciiText(const std::string& text) {
    for (unsigned char ch : text) {
        if (ch < 0x20 || ch > 0x7E) {
            return false;
        }
    }
    return !text.empty();
}

std::string FormatSegDistance(const navigation::NavData& data) {
    if (!data.seg_dis_text.empty()) {
        return data.seg_dis_text;
    }
    if (data.seg_dis >= 0) {
        return std::to_string(data.seg_dis) + "米";
    }
    return {};
}

std::string FormatRouteDistance(const navigation::NavData& data) {
    if (!data.route_dis_text.empty()) {
        return data.route_dis_text;
    }
    if (data.route_dis < 0) {
        return {};
    }
    if (data.route_dis >= 1000) {
        char buffer[32];
        std::snprintf(buffer, sizeof(buffer), "%.1f公里", data.route_dis / 1000.0);
        return buffer;
    }
    return std::to_string(data.route_dis) + "米";
}

std::string FormatRouteTime(const navigation::NavData& data) {
    if (!data.route_time_text.empty()) {
        return data.route_time_text;
    }
    if (!data.eta_text.empty()) {
        return "预计 " + data.eta_text;
    }
    if (data.route_time >= 0) {
        if (data.route_time >= 60) {
            return std::to_string(data.route_time / 60) + "分钟";
        }
        return std::to_string(data.route_time) + "秒";
    }
    return {};
}

uint32_t TrafficLightColor(const std::string& color) {
    if (color == "green") {
        return 0x22C55E;
    }
    if (color == "yellow") {
        return 0xEAB308;
    }
    if (color == "red") {
        return 0xEF4444;
    }
    return 0x6B7280;
}

}  // namespace

NavigationUi::NavigationUi(Display* display, Callbacks callbacks)
    : display_(display), callbacks_(std::move(callbacks)) {
    EnsureBuilt();
}

NavigationUi::~NavigationUi() {
    if (display_ == nullptr) {
        return;
    }
    DisplayLockGuard lock(display_);
    if (!lock) {
        ESP_LOGW(TAG, "加锁失败，导航页资源未释放");
        return;
    }
    if (timer_ != nullptr) {
        lv_timer_delete(timer_);
        timer_ = nullptr;
    }
    if (root_ != nullptr) {
        lv_obj_delete(root_);
        root_ = nullptr;
    }
}

void NavigationUi::EnsureBuilt() {
    if (root_ != nullptr) {
        return;
    }
    BuildRoot();
    timer_ = lv_timer_create(OnUiTimer, kUiTickMs, this);
    if (timer_ == nullptr) {
        ESP_LOGE(TAG, "导航页定时器创建失败");
    }
}

void NavigationUi::BuildRoot() {
    root_ = CatUiCreatePageRoot();
    lv_obj_set_style_bg_color(root_, lv_color_hex(kColorBg), 0);
    lv_obj_set_style_bg_grad_color(root_, lv_color_hex(kColorBgGrad), 0);
    lv_obj_set_style_bg_grad_dir(root_, LV_GRAD_DIR_VER, 0);
    lv_obj_set_style_bg_opa(root_, LV_OPA_COVER, 0);
    lv_obj_set_style_text_font(root_, CatUiTextFont(display_), 0);
    lv_obj_set_style_text_color(root_, lv_color_hex(kColorText), 0);

    BuildHeader();
    BuildContent();
    BuildBanner();
    BuildCloseButton();
}

void NavigationUi::BuildHeader() {
    title_label_ = CreateLabel(root_, "导航", kColorText);
    lv_obj_set_pos(title_label_, 12, 6);

    test_badge_ = CreateLabel(root_, "测试模式", kColorWarn);
    lv_obj_set_pos(test_badge_, 62, 6);
    HideObj(test_badge_);
}

void NavigationUi::BuildCloseButton() {
    close_button_ = lv_button_create(root_);
    lv_obj_set_size(close_button_, 32, 32);
    lv_obj_align(close_button_, LV_ALIGN_TOP_RIGHT, -8, 4);
    lv_obj_set_style_radius(close_button_, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_color(close_button_, lv_color_hex(kColorCloseBg), 0);
    lv_obj_set_style_bg_opa(close_button_, LV_OPA_COVER, 0);
    lv_obj_set_style_bg_color(close_button_, lv_color_hex(kColorCloseBorder), LV_STATE_PRESSED);
    lv_obj_set_style_border_width(close_button_, 1, 0);
    lv_obj_set_style_border_color(close_button_, lv_color_hex(kColorCloseBorder), 0);
    lv_obj_set_style_shadow_width(close_button_, 0, 0);
    lv_obj_set_style_pad_all(close_button_, 0, 0);
    lv_obj_add_event_cb(close_button_, OnCloseClicked, LV_EVENT_CLICKED, this);

    close_icon_ = lv_label_create(close_button_);
    lv_label_set_text(close_icon_, MATERIAL_SYMBOLS_CLOSE);
    lv_obj_set_style_text_font(close_icon_, CatUiIconFont(display_), 0);
    lv_obj_set_style_text_color(close_icon_, lv_color_white(), 0);
    lv_obj_center(close_icon_);
}

void NavigationUi::BuildContent() {
    content_ = lv_obj_create(root_);
    lv_obj_set_pos(content_, 0, 0);
    lv_obj_set_size(content_, LV_HOR_RES, LV_VER_RES);
    lv_obj_set_style_bg_opa(content_, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(content_, 0, 0);
    lv_obj_set_style_radius(content_, 0, 0);
    lv_obj_set_style_pad_all(content_, 0, 0);
    lv_obj_set_style_shadow_width(content_, 0, 0);
    lv_obj_set_scrollbar_mode(content_, LV_SCROLLBAR_MODE_OFF);
    lv_obj_clear_flag(content_, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_remove_flag(content_, LV_OBJ_FLAG_CLICKABLE);
    HideObj(content_);

    BuildManeuverCard();
    BuildSpeedCard();
    BuildTrafficLightCard();
    BuildLanes();
    BuildRemainingCard();
}

void NavigationUi::BuildManeuverCard() {
    maneuver_card_ = CreateCard(content_, 8, 34, 176, 108);

    arrow_box_ = lv_obj_create(maneuver_card_);
    lv_obj_set_pos(arrow_box_, 8, 22);
    lv_obj_set_size(arrow_box_, 64, 64);
    lv_obj_set_style_bg_color(arrow_box_, lv_color_hex(kColorAccentSoft), 0);
    lv_obj_set_style_bg_opa(arrow_box_, LV_OPA_COVER, 0);
    lv_obj_set_style_radius(arrow_box_, 12, 0);
    lv_obj_set_style_border_width(arrow_box_, 1, 0);
    lv_obj_set_style_border_color(arrow_box_, lv_color_hex(0x2B3A5A), 0);
    lv_obj_set_style_pad_all(arrow_box_, 0, 0);
    lv_obj_set_style_shadow_width(arrow_box_, 0, 0);
    lv_obj_set_scrollbar_mode(arrow_box_, LV_SCROLLBAR_MODE_OFF);
    lv_obj_clear_flag(arrow_box_, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_remove_flag(arrow_box_, LV_OBJ_FLAG_CLICKABLE);
    BuildArrow();

    distance_label_ = CreateLabel(maneuver_card_, "--", kColorText);
    lv_obj_set_pos(distance_label_, 76, 2);
    SetupEllipsisLabel(distance_label_, 94);

    next_road_label_ = CreateLabel(maneuver_card_, "", kColorNextRoad);
    lv_obj_set_pos(next_road_label_, 76, 48);
    SetupEllipsisLabel(next_road_label_, 94);
    HideObj(next_road_label_);

    road_label_ = CreateLabel(maneuver_card_, "", kColorMuted);
    lv_obj_set_pos(road_label_, 76, 76);
    SetupEllipsisLabel(road_label_, 94);
    HideObj(road_label_);
}

void NavigationUi::BuildArrow() {
    for (int i = 0; i < kArrowLines; ++i) {
        lv_obj_t* line = lv_line_create(arrow_box_);
        lv_obj_set_pos(line, 0, 0);
        lv_obj_set_size(line, 64, 64);
        lv_obj_set_style_line_width(line, 6, 0);
        lv_obj_set_style_line_color(line, lv_color_hex(kColorArrow), 0);
        lv_obj_set_style_line_rounded(line, true, 0);
        lv_obj_remove_flag(line, LV_OBJ_FLAG_CLICKABLE);
        HideObj(line);
        arrow_lines_[i] = line;
    }

    arrow_question_ = CreateLabel(arrow_box_, "?", kColorArrow);
    lv_obj_set_style_text_font(arrow_question_, &font_noto_sans_basic_30_4, 0);
    lv_obj_center(arrow_question_);
    HideObj(arrow_question_);
}

void NavigationUi::BuildSpeedCard() {
    speed_card_ = CreateCard(content_, 188, 34, 124, 62);

    speed_label_ = CreateLabel(speed_card_, "--", kColorText);
    lv_obj_set_style_text_font(speed_label_, &font_noto_sans_basic_30_4, 0);
    lv_obj_set_style_text_align(speed_label_, LV_TEXT_ALIGN_CENTER, 0);
    lv_obj_set_width(speed_label_, 116);
    lv_label_set_long_mode(speed_label_, LV_LABEL_LONG_MODE_DOTS);
    lv_obj_align(speed_label_, LV_ALIGN_TOP_MID, 0, 0);
    HideObj(speed_card_);

    speed_unit_ = CreateLabel(speed_card_, "km/h", kColorMuted);
    lv_obj_set_style_text_font(speed_unit_, &font_noto_sans_basic_14_1, 0);
    lv_obj_align(speed_unit_, LV_ALIGN_BOTTOM_MID, 0, -2);
}

void NavigationUi::BuildTrafficLightCard() {
    traffic_card_ = CreateCard(content_, 188, 100, 124, 42);
    HideObj(traffic_card_);

    traffic_dot_ = lv_obj_create(traffic_card_);
    lv_obj_set_pos(traffic_dot_, 12, 12);
    lv_obj_set_size(traffic_dot_, 18, 18);
    lv_obj_set_style_radius(traffic_dot_, LV_RADIUS_CIRCLE, 0);
    lv_obj_set_style_bg_color(traffic_dot_, lv_color_hex(0x6B7280), 0);
    lv_obj_set_style_bg_opa(traffic_dot_, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(traffic_dot_, 0, 0);
    lv_obj_set_style_pad_all(traffic_dot_, 0, 0);
    lv_obj_set_style_shadow_width(traffic_dot_, 0, 0);
    lv_obj_clear_flag(traffic_dot_, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_remove_flag(traffic_dot_, LV_OBJ_FLAG_CLICKABLE);

    traffic_count_label_ = CreateLabel(traffic_card_, "--", kColorText);
    lv_obj_set_pos(traffic_count_label_, 38, 7);
    SetupEllipsisLabel(traffic_count_label_, 78);
}

void NavigationUi::BuildLanes() {
    lanes_row_ = lv_obj_create(content_);
    lv_obj_set_pos(lanes_row_, 8, 146);
    lv_obj_set_size(lanes_row_, 304, 30);
    lv_obj_set_style_bg_opa(lanes_row_, LV_OPA_TRANSP, 0);
    lv_obj_set_style_border_width(lanes_row_, 0, 0);
    lv_obj_set_style_radius(lanes_row_, 0, 0);
    lv_obj_set_style_pad_all(lanes_row_, 0, 0);
    lv_obj_set_style_shadow_width(lanes_row_, 0, 0);
    lv_obj_set_style_pad_column(lanes_row_, 5, 0);
    lv_obj_set_scrollbar_mode(lanes_row_, LV_SCROLLBAR_MODE_OFF);
    lv_obj_clear_flag(lanes_row_, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_remove_flag(lanes_row_, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_flex_flow(lanes_row_, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(lanes_row_, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER,
                          LV_FLEX_ALIGN_CENTER);
    HideObj(lanes_row_);

    for (int i = 0; i < kMaxLanes; ++i) {
        lv_obj_t* box = lv_obj_create(lanes_row_);
        lv_obj_set_size(box, 30, 28);
        lv_obj_set_style_radius(box, 7, 0);
        lv_obj_set_style_bg_color(box, lv_color_hex(kColorLaneIdle), 0);
        lv_obj_set_style_bg_opa(box, LV_OPA_COVER, 0);
        lv_obj_set_style_border_width(box, 1, 0);
        lv_obj_set_style_border_color(box, lv_color_hex(kColorLaneBorder), 0);
        lv_obj_set_style_pad_all(box, 0, 0);
        lv_obj_set_style_shadow_width(box, 0, 0);
        lv_obj_clear_flag(box, LV_OBJ_FLAG_SCROLLABLE);
        lv_obj_remove_flag(box, LV_OBJ_FLAG_CLICKABLE);
        HideObj(box);

        lv_obj_t* label = CreateLabel(box, "", kColorLaneText);
        lv_obj_set_style_text_font(label, &font_noto_sans_basic_14_1, 0);
        lv_obj_center(label);

        lane_boxes_[i] = box;
        lane_labels_[i] = label;
    }
}

void NavigationUi::BuildRemainingCard() {
    remaining_card_ = CreateCard(content_, 8, 180, 304, 58);
    HideObj(remaining_card_);

    remain_dist_label_ = CreateLabel(remaining_card_, "--", kColorText);
    lv_obj_set_pos(remain_dist_label_, 12, 1);
    SetupEllipsisLabel(remain_dist_label_, 158);

    remain_time_label_ = CreateLabel(remaining_card_, "", kColorMuted);
    lv_obj_set_pos(remain_time_label_, 12, 29);
    SetupEllipsisLabel(remain_time_label_, 180);

    remain_lights_label_ = CreateLabel(remaining_card_, "", kColorWarn);
    lv_obj_align(remain_lights_label_, LV_ALIGN_TOP_RIGHT, -12, 1);
    lv_obj_set_style_text_align(remain_lights_label_, LV_TEXT_ALIGN_RIGHT, 0);
    SetupEllipsisLabel(remain_lights_label_, 116);
    HideObj(remain_lights_label_);
}

void NavigationUi::BuildBanner() {
    banner_ = lv_obj_create(root_);
    lv_obj_set_size(banner_, 190, 40);
    lv_obj_align(banner_, LV_ALIGN_CENTER, 0, 4);
    lv_obj_set_style_radius(banner_, 20, 0);
    lv_obj_set_style_bg_color(banner_, lv_color_hex(kColorBannerIdle), 0);
    lv_obj_set_style_bg_opa(banner_, LV_OPA_COVER, 0);
    lv_obj_set_style_border_width(banner_, 0, 0);
    lv_obj_set_style_pad_all(banner_, 0, 0);
    lv_obj_set_style_shadow_width(banner_, 14, 0);
    lv_obj_set_style_shadow_opa(banner_, LV_OPA_40, 0);
    lv_obj_set_style_shadow_color(banner_, lv_color_black(), 0);
    lv_obj_set_style_pad_column(banner_, 6, 0);
    lv_obj_set_scrollbar_mode(banner_, LV_SCROLLBAR_MODE_OFF);
    lv_obj_clear_flag(banner_, LV_OBJ_FLAG_SCROLLABLE);
    lv_obj_remove_flag(banner_, LV_OBJ_FLAG_CLICKABLE);
    lv_obj_set_flex_flow(banner_, LV_FLEX_FLOW_ROW);
    lv_obj_set_flex_align(banner_, LV_FLEX_ALIGN_CENTER, LV_FLEX_ALIGN_CENTER,
                          LV_FLEX_ALIGN_CENTER);

    banner_icon_ = CreateLabel(banner_, MATERIAL_SYMBOLS_WARNING, 0xFFFFFF);
    lv_obj_set_style_text_font(banner_icon_, CatUiIconFont(display_), 0);

    banner_text_ = CreateLabel(banner_, "等待导航数据", 0xFFFFFF);
    HideObj(banner_);
}

void NavigationUi::Show(bool manual) {
    EnsureBuilt();
    if (root_ == nullptr) {
        return;
    }
    visible_ = true;
    manual_hold_ = manual;
    inactive_since_us_ = 0;
    lv_obj_remove_flag(root_, LV_OBJ_FLAG_HIDDEN);
    lv_obj_move_foreground(root_);
    RefreshFromService(true);
    ESP_LOGI(TAG, "导航页显示 (manual=%d)", manual ? 1 : 0);
}

void NavigationUi::Hide() {
    if (visible_) {
        ESP_LOGI(TAG, "导航页隐藏");
    }
    visible_ = false;
    manual_hold_ = false;
    inactive_since_us_ = 0;
    if (root_ != nullptr) {
        lv_obj_add_flag(root_, LV_OBJ_FLAG_HIDDEN);
    }
}

void NavigationUi::Dismiss() {
    dismissed_ = true;
    manual_hold_ = false;
}

void NavigationUi::RefreshTheme() {
    if (root_ == nullptr) {
        return;
    }
    lv_obj_set_style_text_font(root_, CatUiTextFont(display_), 0);
    if (close_icon_ != nullptr) {
        lv_obj_set_style_text_font(close_icon_, CatUiIconFont(display_), 0);
    }
    if (banner_icon_ != nullptr) {
        lv_obj_set_style_text_font(banner_icon_, CatUiIconFont(display_), 0);
    }
    render_valid_ = false;
    arrow_rendered_ = false;
    if (visible_) {
        RefreshFromService(true);
    }
}

void NavigationUi::OnUiTimer(lv_timer_t* timer) {
    auto* self = static_cast<NavigationUi*>(lv_timer_get_user_data(timer));
    if (self != nullptr) {
        self->Tick();
    }
}

void NavigationUi::OnCloseClicked(lv_event_t* event) {
    auto* self = static_cast<NavigationUi*>(lv_event_get_user_data(event));
    if (self == nullptr) {
        return;
    }
    self->dismissed_ = true;
    self->manual_hold_ = false;
    if (self->callbacks_.on_request_hide) {
        self->callbacks_.on_request_hide();
    }
}

void NavigationUi::Tick() {
    if (root_ == nullptr) {
        return;
    }
    const auto state = NavMqttService::GetInstance().GetState();
    const int64_t now_us = esp_timer_get_time();
    const NavEvaluation eval = EvaluateNavState(state, now_us);

    // 导航会话结束（idle / 过期 / 离线）后解除“本次会话已关闭”，
    // 下次出现新的 navigating 才重新自动弹出。
    if (!eval.active) {
        dismissed_ = false;
    }

    if (eval.active) {
        inactive_since_us_ = 0;
        if (!visible_) {
            const bool blocked = callbacks_.is_blocked && callbacks_.is_blocked();
            if (!dismissed_ && !blocked && callbacks_.on_request_show) {
                callbacks_.on_request_show();
                return;  // Show() 已刷新内容
            }
        }
    } else {
        if (inactive_since_us_ == 0) {
            inactive_since_us_ = now_us;
        }
        if (visible_ && !manual_hold_ && !dismissed_) {
            const bool idle = eval.has_snapshot && eval.idle;
            const bool grace_elapsed = (now_us - inactive_since_us_) >= kHideGraceUs;
            if (idle || grace_elapsed) {
                if (callbacks_.on_request_hide) {
                    callbacks_.on_request_hide();
                }
                return;
            }
        }
    }

    if (visible_) {
        RefreshFromService(false);
    }
}

void NavigationUi::RefreshFromService(bool force) {
    if (!visible_ || root_ == nullptr) {
        return;
    }
    const auto state = NavMqttService::GetInstance().GetState();
    const int64_t now_us = esp_timer_get_time();
    const NavEvaluation eval = EvaluateNavState(state, now_us);

    if (!force && render_valid_ && state.snapshot_revision == rendered_snapshot_rev_ &&
        state.status_revision == rendered_status_rev_ && eval.active == rendered_active_ &&
        eval.has_snapshot == rendered_has_snapshot_ && eval.stale == rendered_stale_ &&
        eval.offline == rendered_offline_ && eval.idle == rendered_idle_) {
        return;
    }

    render_valid_ = true;
    rendered_snapshot_rev_ = state.snapshot_revision;
    rendered_status_rev_ = state.status_revision;
    rendered_active_ = eval.active;
    rendered_has_snapshot_ = eval.has_snapshot;
    rendered_stale_ = eval.stale;
    rendered_offline_ = eval.offline;
    rendered_idle_ = eval.idle;

    if (eval.has_snapshot && state.snapshot.from_test) {
        ShowObj(test_badge_);
    } else {
        HideObj(test_badge_);
    }

    if (eval.active) {
        HideObj(banner_);
        ShowObj(content_);
        ApplyContent(state.snapshot);
        ESP_LOGI(TAG, "导航页刷新: state=%d maneuver=%s seg=%s next=%s road=%s speed=%d/%d tl=%s:%d lanes=%d",
                 static_cast<int>(state.snapshot.state), state.snapshot.maneuver.c_str(),
                 state.snapshot.seg_dis_text.c_str(), state.snapshot.next_road.c_str(),
                 state.snapshot.road.c_str(), state.snapshot.speed, state.snapshot.limit,
                 state.snapshot.traffic_light.color.c_str(), state.snapshot.traffic_light.countdown,
                 static_cast<int>(state.snapshot.lanes.items.size()));
    } else {
        HideObj(content_);
        std::string text;
        uint32_t background = kColorBannerIdle;
        if (!eval.has_snapshot) {
            text = "等待导航数据";
        } else if (eval.idle) {
            text = "当前未在导航";
        } else if (eval.offline || eval.stale) {
            text = "信号丢失";
            background = kColorBannerLost;
        } else {
            text = "当前未在导航";
        }
        lv_label_set_text(banner_text_, text.c_str());
        lv_obj_set_style_bg_color(banner_, lv_color_hex(background), 0);
        ShowObj(banner_);
        lv_obj_move_foreground(banner_);
        ESP_LOGI(TAG, "导航页横幅: %s", text.c_str());
    }

    if (close_button_ != nullptr) {
        lv_obj_move_foreground(close_button_);
    }
}

void NavigationUi::ApplyContent(const navigation::NavData& data) {
    ApplyArrow(data.maneuver);

    const std::string seg = FormatSegDistance(data);
    if (!seg.empty()) {
        const bool ascii = IsAsciiText(seg);
        lv_obj_set_style_text_font(
            distance_label_, ascii ? &font_noto_sans_basic_30_4 : CatUiTextFont(display_), 0);
        lv_obj_set_pos(distance_label_, 76, ascii ? 2 : 8);
        lv_label_set_text(distance_label_, seg.c_str());
        ShowObj(distance_label_);
    } else {
        HideObj(distance_label_);
    }

    if (!data.next_road.empty()) {
        lv_label_set_text(next_road_label_, data.next_road.c_str());
        ShowObj(next_road_label_);
    } else {
        HideObj(next_road_label_);
    }

    if (!data.road.empty()) {
        lv_label_set_text(road_label_, data.road.c_str());
        ShowObj(road_label_);
    } else {
        HideObj(road_label_);
    }

    if (data.speed >= 0) {
        std::string speed_text = std::to_string(data.speed);
        if (data.limit > 0) {
            speed_text += " / ";
            speed_text += std::to_string(data.limit);
        }
        // "120 / 120" 这类长组合在 124px 宽的卡片里 30px 字体会被截断，退到 20px。
        const bool big = speed_text.size() <= 8;
        lv_obj_set_style_text_font(
            speed_label_, big ? &font_noto_sans_basic_30_4 : CatUiTextFont(display_), 0);
        lv_obj_align(speed_label_, LV_ALIGN_TOP_MID, 0, big ? 0 : 6);
        lv_label_set_text(speed_label_, speed_text.c_str());
        ShowObj(speed_card_);
    } else {
        HideObj(speed_card_);
    }

    UpdateTrafficLight(data.traffic_light);
    UpdateLanes(data);

    const std::string route_dis = FormatRouteDistance(data);
    const std::string route_time = FormatRouteTime(data);
    std::string lights;
    if (data.remain_lights > 0) {
        lights = std::to_string(data.remain_lights) + "个红绿灯";
    }

    if (!route_dis.empty()) {
        lv_obj_set_pos(remain_dist_label_, 12, route_time.empty() ? 15 : 1);
        lv_label_set_text(remain_dist_label_, route_dis.c_str());
        ShowObj(remain_dist_label_);
    } else {
        HideObj(remain_dist_label_);
    }
    if (!route_time.empty()) {
        lv_obj_set_pos(remain_time_label_, 12, route_dis.empty() ? 15 : 29);
        lv_label_set_text(remain_time_label_, route_time.c_str());
        ShowObj(remain_time_label_);
    } else {
        HideObj(remain_time_label_);
    }
    if (!lights.empty()) {
        lv_label_set_text(remain_lights_label_, lights.c_str());
        ShowObj(remain_lights_label_);
    } else {
        HideObj(remain_lights_label_);
    }
    if (!route_dis.empty() || !route_time.empty() || !lights.empty()) {
        ShowObj(remaining_card_);
    } else {
        HideObj(remaining_card_);
    }
}

void NavigationUi::UpdateTrafficLight(const navigation::TrafficLightInfo& tl) {
    if (!tl.present || tl.countdown < 0) {
        HideObj(traffic_card_);
        return;
    }
    lv_obj_set_style_bg_color(traffic_dot_, lv_color_hex(TrafficLightColor(tl.color)), 0);
    const std::string countdown = std::to_string(tl.countdown) + "秒";
    lv_label_set_text(traffic_count_label_, countdown.c_str());
    ShowObj(traffic_card_);
}

void NavigationUi::UpdateLanes(const navigation::NavData& data) {
    const bool show_lanes =
        data.has_lanes && data.lanes.enabled && !data.lanes.items.empty();
    if (!show_lanes) {
        HideObj(lanes_row_);
        return;
    }
    ShowObj(lanes_row_);
    const size_t count = std::min<size_t>(data.lanes.items.size(), kMaxLanes);
    for (int i = 0; i < kMaxLanes; ++i) {
        lv_obj_t* box = lane_boxes_[i];
        if (box == nullptr) {
            continue;
        }
        if (static_cast<size_t>(i) < count) {
            const navigation::LaneItem& item = data.lanes.items[i];
            if (lane_labels_[i] != nullptr) {
                if (item.number > 0) {
                    const std::string number = std::to_string(item.number);
                    lv_label_set_text(lane_labels_[i], number.c_str());
                } else {
                    lv_label_set_text(lane_labels_[i], "");
                }
                lv_obj_set_style_text_color(
                    lane_labels_[i],
                    lv_color_hex(item.selected ? 0xFFFFFF : kColorLaneText), 0);
            }
            lv_obj_set_style_bg_color(
                box, lv_color_hex(item.selected ? kColorLaneSelected : kColorLaneIdle), 0);
            lv_obj_set_style_border_color(
                box,
                lv_color_hex(item.selected ? kColorLaneSelectedBorder : kColorLaneBorder), 0);
            ShowObj(box);
        } else {
            HideObj(box);
        }
    }
}

void NavigationUi::ApplyArrow(const std::string& maneuver) {
    if (arrow_rendered_ && rendered_maneuver_ == maneuver) {
        return;
    }
    rendered_maneuver_ = maneuver;
    arrow_rendered_ = true;

    for (int i = 0; i < kArrowLines; ++i) {
        HideObj(arrow_lines_[i]);
    }
    HideObj(arrow_question_);

    auto set_line = [this](int index, std::initializer_list<std::pair<int, int>> points) {
        if (index < 0 || index >= kArrowLines || arrow_lines_[index] == nullptr) {
            return;
        }
        uint32_t count = 0;
        for (const auto& point : points) {
            if (count >= static_cast<uint32_t>(kMaxArrowPoints)) {
                break;
            }
            arrow_points_[index][count].x = point.first;
            arrow_points_[index][count].y = point.second;
            ++count;
        }
        if (count == 0) {
            return;
        }
        lv_line_set_points(arrow_lines_[index], arrow_points_[index], count);
        ShowObj(arrow_lines_[index]);
    };

    enum class Shape {
        kQuestion,
        kStraight,
        kLeft,
        kSlightLeft,
        kRight,
        kSlightRight,
        kUturnLeft,
        kUturnRight,
        kRoundabout,
        kDestination,
        kFlag,
    };

    Shape shape = Shape::kQuestion;
    if (maneuver == "straight") {
        shape = Shape::kStraight;
    } else if (maneuver == "turn_left" || maneuver == "sharp_left") {
        shape = Shape::kLeft;
    } else if (maneuver == "slight_left") {
        shape = Shape::kSlightLeft;
    } else if (maneuver == "turn_right" || maneuver == "sharp_right") {
        shape = Shape::kRight;
    } else if (maneuver == "slight_right") {
        shape = Shape::kSlightRight;
    } else if (maneuver == "uturn_left") {
        shape = Shape::kUturnLeft;
    } else if (maneuver == "uturn_right") {
        shape = Shape::kUturnRight;
    } else if (maneuver == "roundabout_enter" || maneuver == "roundabout_exit") {
        shape = Shape::kRoundabout;
    } else if (maneuver == "destination") {
        shape = Shape::kDestination;
    } else if (maneuver == "waypoint" || maneuver == "service_area" ||
               maneuver == "tollgate" || maneuver == "tunnel") {
        shape = Shape::kFlag;
    }

    switch (shape) {
        case Shape::kStraight:
            set_line(0, {{32, 56}, {32, 14}});
            set_line(1, {{20, 26}, {32, 14}, {44, 26}});
            break;
        case Shape::kLeft:
            set_line(0, {{40, 56}, {40, 36}, {22, 36}});
            set_line(1, {{34, 24}, {22, 36}, {34, 48}});
            break;
        case Shape::kSlightLeft:
            set_line(0, {{42, 56}, {22, 30}});
            set_line(1, {{22, 44}, {22, 30}, {36, 30}});
            break;
        case Shape::kRight:
            set_line(0, {{24, 56}, {24, 36}, {42, 36}});
            set_line(1, {{30, 24}, {42, 36}, {30, 48}});
            break;
        case Shape::kSlightRight:
            set_line(0, {{22, 56}, {42, 30}});
            set_line(1, {{42, 44}, {42, 30}, {28, 30}});
            break;
        case Shape::kUturnLeft:
            set_line(0, {{46, 54}, {46, 28}, {22, 28}, {22, 44}});
            set_line(1, {{10, 32}, {22, 44}, {34, 32}});
            break;
        case Shape::kUturnRight:
            set_line(0, {{18, 54}, {18, 28}, {42, 28}, {42, 44}});
            set_line(1, {{30, 32}, {42, 44}, {54, 32}});
            break;
        case Shape::kRoundabout:
            set_line(0, {{45, 36}, {43, 44}, {38, 49}, {30, 51}, {22, 49}, {17, 44},
                         {15, 36}, {17, 28}, {22, 23}, {30, 21}, {38, 23}, {43, 28},
                         {45, 36}});
            set_line(1, {{36, 28}, {48, 14}});
            set_line(2, {{36, 14}, {48, 14}, {48, 26}});
            break;
        case Shape::kDestination:
            set_line(0, {{20, 56}, {20, 12}});
            set_line(1, {{20, 12}, {46, 12}, {46, 30}, {20, 30}});
            set_line(2, {{24, 42}, {30, 48}, {42, 36}});
            break;
        case Shape::kFlag:
            set_line(0, {{22, 56}, {22, 12}});
            set_line(1, {{22, 12}, {46, 12}, {46, 30}, {22, 30}});
            break;
        case Shape::kQuestion:
        default:
            ShowObj(arrow_question_);
            break;
    }
}
