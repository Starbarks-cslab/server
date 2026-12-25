#pragma once

#include "server_config.h"

#include <atomic>
#include <deque>
#include <functional>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

struct mosquitto;
struct mosquitto_message;

class IMqttPublisher {
public:
    virtual ~IMqttPublisher() = default;

    /** @brief Queues a message when connected; returns false if unavailable or full. */
    virtual bool publish(std::string topic, std::string payload, int qos = 0, bool retain = false) = 0;
    virtual bool connected() const noexcept = 0;
};

class MqttPublisher final : public IMqttPublisher {
public:
    using MessageHandler = std::function<void(const std::string& topic, const std::string& payload)>;

    explicit MqttPublisher(ServerConfig::MqttSettings config);
    ~MqttPublisher() override;

    MqttPublisher(const MqttPublisher&) = delete;
    MqttPublisher& operator=(const MqttPublisher&) = delete;

    bool publish(std::string topic, std::string payload, int qos = 0, bool retain = false) override;
    bool connected() const noexcept override { return m_connected; }

    /**
     * @brief Subscribes to a topic filter, now and after every reconnection.
     * The handler runs on the MQTT thread and must not throw.
     */
    void subscribe(std::string filter, int qos, MessageHandler handler);

private:
    struct PendingMessage {
        std::string topic;
        std::string payload;
        int qos;
        bool retain;
    };
    struct Subscription {
        std::string filter;
        int qos;
        MessageHandler handler;
    };

    static void on_connect(mosquitto* client, void* self, int rc);
    static void on_disconnect(mosquitto* client, void* self, int rc);
    static void on_message(mosquitto* client, void* self, const mosquitto_message* message);

    void run();
    void publish_pending_messages();
    void subscribe_pending();
    void shutdown_session();

    ServerConfig::MqttSettings m_config;
    std::string m_status_topic;
    mosquitto* m_client = nullptr;
    std::atomic<bool> m_stop{false};
    std::atomic<bool> m_connected{false};
    std::mutex m_pending_mutex;
    std::deque<PendingMessage> m_pending_messages;
    std::mutex m_subscription_mutex;
    std::vector<Subscription> m_subscriptions;
    std::atomic<bool> m_subscribe_needed{false};
    std::thread m_thread;
};