#ifndef QUANDONG_S3_DEV_4G_NAV_MQTT_H_
#define QUANDONG_S3_DEV_4G_NAV_MQTT_H_

#include "mqtt.h"
#include "nav_snapshot.h"

#include <freertos/FreeRTOS.h>
#include <freertos/task.h>

#include <atomic>
#include <cstdint>
#include <deque>
#include <memory>
#include <mutex>
#include <string>

// 独立的导航 MQTT 客户端：订阅 amapbridge/+/snapshot、status、test，
// 解析后把最新状态保存在互斥量保护的内存里，供 LVGL 定时器拉取。
//
// 线程模型：
//   * MQTT 回调（esp-mqtt 任务 / ML307 UART 任务）只入队原始报文，
//     不解析、不碰 LVGL；
//   * 独立任务负责连接、重连、订阅、解析和更新共享状态；
//   * 显示层在 LVGL 定时器里调用 GetState() 读取快照。
class NavMqttService {
public:
    struct State {
        navigation::NavData snapshot;
        bool has_snapshot = false;
        uint32_t snapshot_revision = 0;
        bool status_known = false;
        bool app_online = true;
        uint32_t status_revision = 0;
        bool mqtt_connected = false;
    };

    static NavMqttService& GetInstance();

    // 由板卡网络事件调用：网络就绪 / 断开时更新，首次就绪时创建后台任务。
    void SetNetworkConnected(bool connected);

    // 线程安全地取一份当前状态（会复制少量字符串）。
    State GetState() const;

private:
    struct IncomingMessage {
        std::string topic;
        std::string payload;
        int64_t received_us = 0;
    };

    NavMqttService();
    ~NavMqttService() = default;

    NavMqttService(const NavMqttService&) = delete;
    NavMqttService& operator=(const NavMqttService&) = delete;

    void EnsureStarted();
    void NotifyWorker();
    void EnqueueMessage(const std::string& topic, const std::string& payload);
    void ProcessInbox();
    void SubscribeTopics();
    void UpdateSnapshot(const navigation::ParsedMessage& parsed, int64_t received_us);
    void UpdateStatus(bool online);

    void OnMqttConnected();
    void OnMqttDisconnected();
    void OnMqttError(const std::string& error);

    static void WorkerEntry(void* arg);
    void WorkerLoop();

    std::string client_id_;

    std::atomic<bool> started_{false};
    std::atomic<bool> network_connected_{false};
    std::atomic<bool> mqtt_connected_{false};
    std::atomic<TaskHandle_t> worker_task_{nullptr};
    std::atomic<bool> connected_event_{false};
    std::atomic<bool> disconnected_event_{false};
    std::atomic<bool> error_event_{false};

    mutable std::mutex state_mutex_;
    State state_;

    std::mutex inbox_mutex_;
    std::deque<IncomingMessage> inbox_;

    // 以下仅在工作任务里访问
    std::unique_ptr<Mqtt> client_;
    bool has_last_seq_ = false;
    uint32_t last_seq_ = 0;
    int64_t last_ts_ms_ = 0;
    int64_t last_seq_us_ = 0;
    int64_t last_bad_log_us_ = 0;
};

// 数据新鲜度 / 会话是否有效（UI 与测试共用，纯函数、不碰 LVGL）。
struct NavEvaluation {
    bool has_snapshot = false;
    bool fresh = false;       // 5 秒内收到且自身未过期
    bool stale = false;       // 本地超时或快照 stale / dataAgeMs 过大
    bool offline = false;     // status 明确 online=false
    bool idle = false;        // state == idle
    bool nav_active = false;  // navigating，或带有效数据的 cruising
    bool active = false;      // 应显示导航内容的最终判断
};

constexpr int64_t kNavFreshTimeoutUs = 5LL * 1000 * 1000;
constexpr int64_t kNavDataAgeStaleMs = 10000;

NavEvaluation EvaluateNavState(const NavMqttService::State& state, int64_t now_us);

#endif  // QUANDONG_S3_DEV_4G_NAV_MQTT_H_
