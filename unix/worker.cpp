#include <hiredis/hiredis.h>
#include <chrono>
#include <csignal>
#include <cstdlib>
#include <iostream>
#include <sstream>
#include <string>
#include <thread>

volatile sig_atomic_t running = 1;

void handle_signal(int) {
    running = 0;
}

redisContext* connect_redis(const std::string& worker_id) {
    while (running) {
        redisContext* c = redisConnect("redis", 6379);
        if (c != nullptr && !c->err) {
            return c;
        }
        if (c) redisFree(c);
        std::cout << "[WORKER " << worker_id << "] Waiting for Redis..." << std::endl;
        std::this_thread::sleep_for(std::chrono::seconds(1));
    }
    return nullptr;
}

int main() {
    struct sigaction sa{};
    sa.sa_handler = handle_signal;
    sigemptyset(&sa.sa_mask);
    sigaction(SIGTERM, &sa, nullptr);
    sigaction(SIGINT, &sa, nullptr);

    const char* env_host = std::getenv("HOSTNAME");
    std::string worker_id = env_host ? env_host : "unknown";

    redisContext* c = connect_redis(worker_id);
    if (!c) {
        std::cout << "[WORKER " << worker_id << "] Stopped before connecting" << std::endl;
        return 0;
    }
    std::cout << "[WORKER " << worker_id << "] Ready for orders" << std::endl;

    while (running) {
        auto* reply = (redisReply*)redisCommand(c, "BLPOP orders 1");
        if (reply && reply->type == REDIS_REPLY_ARRAY && reply->elements == 2) {
            std::stringstream ss(reply->element[1]->str);
            std::string id, item, price_str, qty_str;

            std::getline(ss, id, ':');
            std::getline(ss, item, ':');
            std::getline(ss, price_str, ':');
            std::getline(ss, qty_str, ':');

            if (!qty_str.empty()) {
                int price = std::stoi(price_str);
                int qty = std::stoi(qty_str);
                int subtotal = price * qty;
                int discount = (qty >= 3) ? (subtotal / 10) : 0; // скидка 10% от 3 шт.
                int total = subtotal - discount;

                std::cout << "[WORKER " << worker_id << "] Processing order #" << id
                          << " (" << item << " x" << qty << ")..." << std::endl;
                // Имитация проверки склада и оплаты
                std::this_thread::sleep_for(std::chrono::seconds(2));

                std::string receipt = "Order #" + id +
                                      " | worker=" + worker_id +
                                      " | " + item + " x" + std::to_string(qty) +
                                      " | discount=" + std::to_string(discount) +
                                      " | total=" + std::to_string(total) + " RUB";

                auto* push_reply = (redisReply*)redisCommand(c, "RPUSH results %s", receipt.c_str());
                if (push_reply) freeReplyObject(push_reply);
            }
        }
        if (reply) freeReplyObject(reply);
    }

    redisFree(c);
    std::cout << "[WORKER " << worker_id << "] Stopped cleanly" << std::endl;
    return 0;
}
