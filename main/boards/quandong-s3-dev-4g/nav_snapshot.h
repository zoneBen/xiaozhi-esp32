#ifndef QUANDONG_S3_DEV_4G_NAV_SNAPSHOT_H_
#define QUANDONG_S3_DEV_4G_NAV_SNAPSHOT_H_

#include <cstdint>
#include <string>
#include <vector>

// 手机端 AmapBridge 通过 MQTT 下发的导航快照（协议见 auto-esp32 仓库
// docs/04-ESP32通信协议.md）。这里只做纯数据解析，不碰 LVGL / 网络。
namespace navigation {

enum class NavState {
    kUnknown,
    kIdle,
    kCruising,
    kNavigating,
};

struct TrafficLightInfo {
    bool present = false;
    std::string color;  // green / yellow / red / unknown
    int countdown = -1;
    int dir = 0;
};

struct LaneItem {
    int number = 0;
    int icon = 0;
    bool selected = false;
};

struct LanesInfo {
    bool enabled = false;
    std::vector<LaneItem> items;
};

struct NavData {
    bool from_test = false;
    NavState state = NavState::kUnknown;
    int mode = 0;
    int icon = 0;
    std::string maneuver;
    int seg_dis = -1;
    std::string seg_dis_text;
    std::string next_road;
    std::string next_next_road;
    int next_next_icon = -1;
    int next_seg_dis = -1;
    int route_dis = -1;
    std::string route_dis_text;
    int route_time = -1;
    std::string route_time_text;
    int route_all_dis = -1;
    std::string eta_text;
    int remain_lights = -1;
    std::string end_poi;

    int speed = -1;
    int limit = -1;
    int direction = 0;
    std::string road;

    TrafficLightInfo traffic_light;
    LanesInfo lanes;
    bool has_lanes = false;

    uint32_t seq = 0;
    int64_t ts_ms = 0;
    int64_t data_age_ms = -1;
    bool stale = false;
    // 本地单调时钟（esp_timer_get_time）记录的收包时刻，由服务填写
    int64_t received_us = 0;
};

enum class MessageKind {
    kUnknown,
    kSnapshot,
    kTest,
    kStatus,
};

struct ParsedMessage {
    MessageKind kind = MessageKind::kUnknown;
    NavData snapshot;     // kSnapshot / kTest
    bool online = false;  // kStatus
    uint32_t seq = 0;
    int64_t ts_ms = 0;
};

// 解析一条 MQTT 载荷。未知类型、缺字段或非法 JSON 返回 false。
// 不认识的字段一律忽略，字段缺失时保持默认值（显示层据此隐藏对应块）。
bool ParseNavMessage(const std::string& payload, ParsedMessage& out);

// state == navigating，或 state == cruising 且快照里确实带可显示的数据。
bool IsNavigationActive(const NavData& data);

}  // namespace navigation

#endif  // QUANDONG_S3_DEV_4G_NAV_SNAPSHOT_H_
