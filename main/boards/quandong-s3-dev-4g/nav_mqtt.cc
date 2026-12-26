#include "nav_mqtt.h"

#include "board.h"

#include <esp_log.h>
#include <esp_mac.h>
#include <esp_timer.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>

#include <cstdio>
#include <utility>

#define TAG "NavMqtt"

namespace {

constexpr const char* kBrokerHost = "mqtt.mrcong.cn";
constexpr int kBrokerPort = 1883;
// 小智自己的 MqttProtocol 占用连接号 0，导航用 1（4G 走 Ml307Mqtt 的 mqtt_id=1）。
constexpr int kMqttConnectId = 1;
// 协议约定 keepalive 30s，clean session；EspMqtt 默认 clean session=true，
// Ml307Mqtt 内部显式 AT+MQTTCFG="clean",id,1。
constexpr int kKeepAliveSeconds = 30;
constexpr int64_t kReconnectDelayMs = 5000;
constexpr size_t kMaxInbox = 16;
constexpr int kMaxProcessPerTick = 16;
// 同一条快照（QoS1 重复 / Retain 重复）的判重窗口
constexpr int64_t kSeqDedupeWindowUs = 5LL * 1000 * 1000;

constexpr const char* kTopicSnapshot = "amapbridge/+/snapshot";
constexpr const char* kTopicStatus = "amapbridge/+/status";
constexpr const char* kTopicTest = "amapbridge/+/test";

std::string BuildClientId() {
    uint8_t mac[6] = {};
    if (esp_read_mac(mac, ESP_MAC_WIFI_STA) != ESP_OK) {
        return "amapbridge-esp32-000000";
    }
    // MAC 后 6 位十六进制（小写），对应最后 3 字节
    char suffix[16];
    std::snprintf(suffix, sizeof(suffix), "%02x%02x%02x", mac[3], mac[4], mac[5]);
    return std::string("amapbridge-esp32-") + suffix;
}

const char* StateName(navigation::NavState state) {
    switch (state) {
        case navigation::NavState::kNavigating:
            return "navigating";
        case navigation::NavState::kCruising:
            return "cruising";
        case navigation::NavState::kIdle:
            return "idle";
        case navigation::NavState::kUnknown:
        default:
            return "unknown";
    }
}

}  // namespace

NavEvaluation EvaluateNavState(const NavMqttService::State& state, int64_t now_us) {
    NavEvaluation eval;
    eval.has_snapshot = state.has_snapshot;
    eval.offline = state.status_known && !state.app_online;
    if (!state.has_snapshot) {
        eval.stale = true;
        return eval;
    }

    const navigation::NavData& snap = state.snapshot;
    eval.idle = (snap.state == navigation::NavState::kIdle);
    eval.nav_active = navigation::IsNavigationActive(snap);

    const bool flag_stale = snap.stale ||
                            (snap.data_age_ms >= 0 && snap.data_age_ms > kNavDataAgeStaleMs);
    const bool timed_out =
        snap.received_us <= 0 || now_us < snap.received_us ||
        (now_us - snap.received_us) > kNavFreshTimeoutUs;
    eval.stale = flag_stale || timed_out;
    eval.fresh = !eval.stale;
    eval.active = eval.nav_active && eval.fresh && !eval.offline;
    return eval;
}

NavMqttService& NavMqttService::GetInstance() {
    static NavMqttService instance;
    return instance;
}

NavMqttService::NavMqttService() : client_id_(BuildClientId()) {
}

void NavMqttService::SetNetworkConnected(bool connected) {
    network_connected_.store(connected);
    if (connected) {
        EnsureStarted();
    }
    NotifyWorker();
}

NavMqttService::State NavMqttService::GetState() const {
    std::lock_guard<std::mutex> lock(state_mutex_);
    return state_;
}

void NavMqttService::EnsureStarted() {
    bool expected = false;
    if (!started_.compare_exchange_strong(expected, true)) {
        return;
    }
    if (xTaskCreate(WorkerEntry, "nav_mqtt", 8192, this, 2, nullptr) != pdPASS) {
        started_.store(false);
        ESP_LOGE(TAG, "创建导航 MQTT 任务失败");
    }
}

void NavMqttService::NotifyWorker() {
    const TaskHandle_t handle = worker_task_.load();
    if (handle != nullptr) {
        xTaskNotifyGive(handle);
    }
}

void NavMqttService::EnqueueMessage(const std::string& topic, const std::string& payload) {
    // 只在回调线程里做一次短拷贝，解析留给工作任务，避免阻塞 esp-mqtt / ML307 UART。
    {
        std::lock_guard<std::mutex> lock(inbox_mutex_);
        if (inbox_.size() >= kMaxInbox) {
            inbox_.pop_front();
        }
        inbox_.push_back({topic, payload, esp_timer_get_time()});
    }
    NotifyWorker();
}

void NavMqttService::OnMqttConnected() {
    connected_event_.store(true);
    NotifyWorker();
}

void NavMqttService::OnMqttDisconnected() {
    disconnected_event_.store(true);
    NotifyWorker();
}

void NavMqttService::OnMqttError(const std::string& error) {
    ESP_LOGW(TAG, "MQTT 错误: %s", error.c_str());
    error_event_.store(true);
    NotifyWorker();
}

void NavMqttService::SubscribeTopics() {
    if (client_ == nullptr) {
        return;
    }
    const bool ok_snapshot = client_->Subscribe(kTopicSnapshot, 0);
    const bool ok_status = client_->Subscribe(kTopicStatus, 0);
    const bool ok_test = client_->Subscribe(kTopicTest, 0);
    if (ok_snapshot && ok_status && ok_test) {
        ESP_LOGI(TAG, "已订阅 %s / %s / %s", kTopicSnapshot, kTopicStatus, kTopicTest);
    } else {
        ESP_LOGW(TAG, "订阅结果: snapshot=%d status=%d test=%d", ok_snapshot, ok_status, ok_test);
    }
}

void NavMqttService::WorkerEntry(void* arg) {
    static_cast<NavMqttService*>(arg)->WorkerLoop();
}

void NavMqttService::WorkerLoop() {
    worker_task_.store(xTaskGetCurrentTaskHandle());

    bool connected = false;
    int64_t retry_at_ms = 0;

    for (;;) {
        const int64_t now_ms = esp_timer_get_time() / 1000;

        if (!network_connected_.load()) {
            if (connected) {
                connected = false;
                mqtt_connected_.store(false);
                {
                    std::lock_guard<std::mutex> lock(state_mutex_);
                    state_.mqtt_connected = false;
                }
            }
            connected_event_.store(false);
            disconnected_event_.store(false);
            error_event_.store(false);
            retry_at_ms = 0;
        } else {
            // 先消费断线 / 错误事件
            if (disconnected_event_.exchange(false) || error_event_.exchange(false)) {
                connected_event_.store(false);
                if (connected) {
                    connected = false;
                    mqtt_connected_.store(false);
                    {
                        std::lock_guard<std::mutex> lock(state_mutex_);
                        state_.mqtt_connected = false;
                    }
                }
                retry_at_ms = now_ms + kReconnectDelayMs;
                ESP_LOGW(TAG, "MQTT 断开，%d 秒后重连", static_cast<int>(kReconnectDelayMs / 1000));
            }

            // 驱动回调报告连接建立（包括 esp-mqtt 自动重连成功）
            if (connected_event_.exchange(false)) {
                if (network_connected_.load()) {
                    if (!connected) {
                        connected = true;
                        mqtt_connected_.store(true);
                        {
                            std::lock_guard<std::mutex> lock(state_mutex_);
                            state_.mqtt_connected = true;
                        }
                    }
                    retry_at_ms = 0;
                    SubscribeTopics();
                }
            }

            if (client_ == nullptr) {
                NetworkInterface* network = Board::GetInstance().GetNetwork();
                if (network != nullptr) {
                    client_ = network->CreateMqtt(kMqttConnectId);
                    if (client_ != nullptr) {
                        client_->SetKeepAlive(kKeepAliveSeconds);
                        client_->OnConnected([this]() { OnMqttConnected(); });
                        client_->OnDisconnected([this]() { OnMqttDisconnected(); });
                        client_->OnError([this](const std::string& error) { OnMqttError(error); });
                        client_->OnMessage([this](const std::string& topic, const std::string& payload) {
                            EnqueueMessage(topic, payload);
                        });
                    }
                }
                if (client_ == nullptr) {
                    retry_at_ms = now_ms + kReconnectDelayMs;
                }
            }

            if (client_ != nullptr && !connected && now_ms >= retry_at_ms) {
                ESP_LOGI(TAG, "连接 %s:%d (clientId=%s)", kBrokerHost, kBrokerPort,
                         client_id_.c_str());
                if (client_->Connect(kBrokerHost, kBrokerPort, client_id_, "", "")) {
                    connected = true;
                    connected_event_.store(false);  // Connect 期间的 connected 回调
                    mqtt_connected_.store(true);
                    {
                        std::lock_guard<std::mutex> lock(state_mutex_);
                        state_.mqtt_connected = true;
                    }
                    SubscribeTopics();
                    retry_at_ms = 0;
                } else {
                    mqtt_connected_.store(false);
                    // Connect 可能阻塞了十几秒，重试时间按返回后的时钟重新算
                    retry_at_ms = esp_timer_get_time() / 1000 + kReconnectDelayMs;
                    ESP_LOGW(TAG, "MQTT 连接失败，%d 秒后重试",
                             static_cast<int>(kReconnectDelayMs / 1000));
                }
            }
        }

        ProcessInbox();
        // 回调只发 notify，唤醒即处理；100ms 只是兜底轮询。
        ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(100));
    }
}

void NavMqttService::UpdateSnapshot(const navigation::ParsedMessage& parsed, int64_t received_us) {
    const navigation::NavData& data = parsed.snapshot;

    // 判重：QoS1 重复或 Retain 重放的同一条快照直接忽略；若对端进程重启导致 seq
    // 回绕（ts 变新），下面的 `ts <= last_ts` 条件会自动放行并重置记录。
    if (!data.from_test) {
        if (has_last_seq_ && parsed.seq <= last_seq_ &&
            (received_us - last_seq_us_) < kSeqDedupeWindowUs &&
            parsed.ts_ms <= last_ts_ms_) {
            return;
        }
        has_last_seq_ = true;
        last_seq_ = parsed.seq;
        last_ts_ms_ = parsed.ts_ms;
        last_seq_us_ = received_us;
    }

    std::lock_guard<std::mutex> lock(state_mutex_);
    const bool state_changed =
        !state_.has_snapshot || state_.snapshot.state != data.state || data.from_test;
    state_.snapshot = data;
    state_.snapshot.received_us = received_us;
    state_.has_snapshot = true;
    ++state_.snapshot_revision;
    if (state_changed) {
        ESP_LOGI(TAG, "导航快照 type=%s state=%s seq=%u", data.from_test ? "test" : "snapshot",
                 StateName(data.state), static_cast<unsigned>(data.seq));
    }
}

void NavMqttService::UpdateStatus(bool online) {
    std::lock_guard<std::mutex> lock(state_mutex_);
    const bool changed = !state_.status_known || state_.app_online != online;
    state_.status_known = true;
    state_.app_online = online;
    if (changed) {
        ++state_.status_revision;
        ESP_LOGI(TAG, "手机导航状态: %s", online ? "online" : "offline");
    }
}

void NavMqttService::ProcessInbox() {
    for (int i = 0; i < kMaxProcessPerTick; ++i) {
        IncomingMessage message;
        {
            std::lock_guard<std::mutex> lock(inbox_mutex_);
            if (inbox_.empty()) {
                return;
            }
            message = std::move(inbox_.front());
            inbox_.pop_front();
        }

        navigation::ParsedMessage parsed;
        if (!navigation::ParseNavMessage(message.payload, parsed)) {
            const int64_t now_us = esp_timer_get_time();
            if (now_us - last_bad_log_us_ > 5LL * 1000 * 1000) {
                last_bad_log_us_ = now_us;
                ESP_LOGW(TAG, "忽略无法解析的导航消息 (%u 字节, topic=%s)",
                         static_cast<unsigned>(message.payload.size()), message.topic.c_str());
            }
            continue;
        }

        if (parsed.kind == navigation::MessageKind::kStatus) {
            UpdateStatus(parsed.online);
        } else if (parsed.kind == navigation::MessageKind::kSnapshot ||
                   parsed.kind == navigation::MessageKind::kTest) {
            UpdateSnapshot(parsed, message.received_us);
        }
    }
}
