#include "nav_snapshot.h"

#include <cJSON.h>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <limits>
#include <utility>

namespace navigation {
namespace {

// 单条载荷的硬上限：协议目标 ≤ 1200 字节，这里放宽到 4KB 防异常报文占用内存。
constexpr size_t kMaxPayloadBytes = 4096;
// 单个字符串字段（路名 / 终点 / 提示）的截断长度，避免被公网 broker 上的
// 异常大报文拖垮；按 UTF-8 字符边界截断。
constexpr size_t kMaxStringBytes = 128;
constexpr int kMaxLaneItems = 16;

const cJSON* GetItem(const cJSON* object, const char* key) {
    if (object == nullptr) {
        return nullptr;
    }
    return cJSON_GetObjectItemCaseSensitive(object, key);
}

bool GetString(const cJSON* object, const char* key, std::string& out) {
    const cJSON* item = GetItem(object, key);
    if (!cJSON_IsString(item) || item->valuestring == nullptr) {
        return false;
    }
    size_t length = std::strlen(item->valuestring);
    if (length > kMaxStringBytes) {
        length = kMaxStringBytes;
        // 不要把 UTF-8 多字节字符截成半个
        while (length > 0 && (static_cast<unsigned char>(item->valuestring[length]) & 0xC0) == 0x80) {
            --length;
        }
    }
    out.assign(item->valuestring, length);
    return true;
}

std::string GetStringOrEmpty(const cJSON* object, const char* key) {
    std::string value;
    GetString(object, key, value);
    return value;
}

bool GetInt(const cJSON* object, const char* key, int& out) {
    const cJSON* item = GetItem(object, key);
    if (!cJSON_IsNumber(item)) {
        return false;
    }
    const double value = item->valuedouble;
    if (!std::isfinite(value) || value < std::numeric_limits<int>::min() ||
        value > std::numeric_limits<int>::max()) {
        return false;
    }
    out = static_cast<int>(value);
    return true;
}

int GetIntOr(const cJSON* object, const char* key, int fallback) {
    int value = fallback;
    if (GetInt(object, key, value)) {
        return value;
    }
    return fallback;
}

bool GetInt64(const cJSON* object, const char* key, int64_t& out) {
    const cJSON* item = GetItem(object, key);
    if (!cJSON_IsNumber(item)) {
        return false;
    }
    const double value = item->valuedouble;
    if (!std::isfinite(value)) {
        return false;
    }
    out = static_cast<int64_t>(value);
    return true;
}

bool GetBool(const cJSON* object, const char* key, bool& out) {
    const cJSON* item = GetItem(object, key);
    if (item == nullptr) {
        return false;
    }
    if (cJSON_IsBool(item)) {
        out = cJSON_IsTrue(item);
        return true;
    }
    // 容忍对端把 bool 发成 0 / 1
    if (cJSON_IsNumber(item)) {
        out = item->valuedouble != 0.0;
        return true;
    }
    return false;
}

std::string LowerAscii(std::string value) {
    for (char& ch : value) {
        ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    }
    return value;
}

NavState ParseState(const std::string& text) {
    if (text == "navigating") {
        return NavState::kNavigating;
    }
    if (text == "cruising") {
        return NavState::kCruising;
    }
    if (text == "idle") {
        return NavState::kIdle;
    }
    return NavState::kUnknown;
}

bool ParseNavObject(const cJSON* root, NavData& data) {
    const cJSON* nav = GetItem(root, "nav");
    if (!cJSON_IsObject(nav)) {
        return false;
    }
    std::string state_text;
    if (!GetString(nav, "state", state_text)) {
        return false;
    }
    data.state = ParseState(LowerAscii(state_text));
    data.mode = GetIntOr(nav, "mode", 0);
    data.icon = GetIntOr(nav, "icon", 0);
    data.maneuver = LowerAscii(GetStringOrEmpty(nav, "maneuver"));
    data.seg_dis = GetIntOr(nav, "segDis", -1);
    data.seg_dis_text = GetStringOrEmpty(nav, "segDisText");
    data.next_road = GetStringOrEmpty(nav, "nextRoad");
    data.next_next_road = GetStringOrEmpty(nav, "nextNextRoad");
    data.next_next_icon = GetIntOr(nav, "nextNextIcon", -1);
    data.next_seg_dis = GetIntOr(nav, "nextSegDis", -1);
    data.route_dis = GetIntOr(nav, "routeDis", -1);
    data.route_dis_text = GetStringOrEmpty(nav, "routeDisText");
    data.route_time = GetIntOr(nav, "routeTime", -1);
    data.route_time_text = GetStringOrEmpty(nav, "routeTimeText");
    data.route_all_dis = GetIntOr(nav, "routeAllDis", -1);
    data.eta_text = GetStringOrEmpty(nav, "etaText");
    data.remain_lights = GetIntOr(nav, "remainLights", -1);
    data.end_poi = GetStringOrEmpty(nav, "endPoi");
    return true;
}

void ParseCarObject(const cJSON* root, NavData& data) {
    const cJSON* car = GetItem(root, "car");
    if (!cJSON_IsObject(car)) {
        return;
    }
    data.speed = GetIntOr(car, "speed", -1);
    data.limit = GetIntOr(car, "limit", -1);
    data.direction = GetIntOr(car, "direction", 0);
    data.road = GetStringOrEmpty(car, "road");
}

void ParseTrafficLightObject(const cJSON* root, NavData& data) {
    const cJSON* tl = GetItem(root, "trafficLight");
    if (!cJSON_IsObject(tl)) {
        return;
    }
    data.traffic_light.present = true;
    data.traffic_light.color = LowerAscii(GetStringOrEmpty(tl, "color"));
    data.traffic_light.countdown = GetIntOr(tl, "countdown", -1);
    data.traffic_light.dir = GetIntOr(tl, "dir", 0);
}

void ParseLanesObject(const cJSON* root, NavData& data) {
    const cJSON* lanes = GetItem(root, "lanes");
    if (!cJSON_IsObject(lanes)) {
        return;
    }
    data.has_lanes = true;
    GetBool(lanes, "enabled", data.lanes.enabled);
    const cJSON* items = GetItem(lanes, "items");
    if (!cJSON_IsArray(items)) {
        return;
    }
    int count = 0;
    const cJSON* item = nullptr;
    cJSON_ArrayForEach(item, items) {
        if (!cJSON_IsObject(item) || count >= kMaxLaneItems) {
            continue;
        }
        LaneItem lane;
        lane.number = GetIntOr(item, "number", 0);
        lane.icon = GetIntOr(item, "icon", 0);
        GetBool(item, "selected", lane.selected);
        data.lanes.items.push_back(lane);
        ++count;
    }
}

}  // namespace

bool ParseNavMessage(const std::string& payload, ParsedMessage& out) {
    out = ParsedMessage{};
    if (payload.empty() || payload.size() > kMaxPayloadBytes) {
        return false;
    }
    cJSON* root = cJSON_ParseWithLength(payload.data(), payload.size());
    if (root == nullptr) {
        return false;
    }

    const std::string type = GetStringOrEmpty(root, "type");
    bool ok = false;

    if (type == "status") {
        bool online = false;
        if (GetBool(root, "online", online)) {
            out.kind = MessageKind::kStatus;
            out.online = online;
            int64_t ts = 0;
            if (GetInt64(root, "ts", ts)) {
                out.ts_ms = ts;
            }
            ok = true;
        }
    } else if (type == "snapshot" || type == "test") {
        NavData data;
        if (ParseNavObject(root, data)) {
            data.from_test = (type == "test");
            ParseCarObject(root, data);
            ParseTrafficLightObject(root, data);
            ParseLanesObject(root, data);

            int64_t seq = 0;
            if (GetInt64(root, "seq", seq) && seq >= 0) {
                data.seq = static_cast<uint32_t>(seq);
            }
            int64_t ts = 0;
            if (GetInt64(root, "ts", ts)) {
                data.ts_ms = ts;
            }
            int64_t data_age = -1;
            if (GetInt64(root, "dataAgeMs", data_age)) {
                data.data_age_ms = data_age;
            }
            bool stale = false;
            if (GetBool(root, "stale", stale)) {
                data.stale = stale;
            }

            out.kind = data.from_test ? MessageKind::kTest : MessageKind::kSnapshot;
            out.seq = data.seq;
            out.ts_ms = data.ts_ms;
            out.snapshot = std::move(data);
            ok = true;
        }
    }

    cJSON_Delete(root);
    return ok;
}

bool IsNavigationActive(const NavData& data) {
    if (data.state == NavState::kNavigating) {
        return true;
    }
    if (data.state != NavState::kCruising) {
        return false;
    }
    // 巡航快照可能只有 state；只有确实带转向/距离/道路信息时才算可显示。
    if (data.seg_dis >= 0 || !data.seg_dis_text.empty() || !data.next_road.empty() ||
        data.route_dis >= 0 || !data.route_dis_text.empty() ||
        (!data.maneuver.empty() && data.maneuver != "none" && data.maneuver != "unknown")) {
        return true;
    }
    return !data.road.empty() || data.speed >= 0;
}

}  // namespace navigation
