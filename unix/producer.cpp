#include <hiredis/hiredis.h>
#include <chrono>
#include <iostream>
#include <mutex>
#include <random>
#include <string>
#include <thread>
#include <vector>

struct Product {
    std::string name;
    int price;
};

std::mutex log_mtx;

redisContext* connect_redis(const std::string& tag) {
    while (true) {
        redisContext* c = redisConnect("redis", 6379);
        if (c != nullptr && !c->err) {
            return c;
        }
        if (c) redisFree(c);
        {
            std::lock_guard<std::mutex> lock(log_mtx);
            std::cout << "[" << tag << "] Waiting for Redis..." << std::endl;
        }
        std::this_thread::sleep_for(std::chrono::seconds(1));
    }
}

void listen_results() {
    redisContext* c = connect_redis("RECEIPTS");
    while (true) {
        auto* reply = (redisReply*)redisCommand(c, "BLPOP results 0");
        if (reply && reply->type == REDIS_REPLY_ARRAY && reply->elements == 2) {
            std::lock_guard<std::mutex> lock(log_mtx);
            std::cout << "[RECEIPT] " << reply->element[1]->str << std::endl;
        }
        if (reply) freeReplyObject(reply);
    }
    redisFree(c);
}

int main() {
    std::thread listener(listen_results);
    listener.detach();

    redisContext* c = connect_redis("PRODUCER");
    {
        std::lock_guard<std::mutex> lock(log_mtx);
        std::cout << "[PRODUCER] Connected to Redis" << std::endl;
    }

    const std::vector<Product> catalog = {
        {"Coffee", 250},
        {"Pizza", 700},
        {"Burger", 450},
        {"Sushi", 900},
        {"Salad", 350}
    };

    std::mt19937 rng(std::random_device{}());
    std::uniform_int_distribution<size_t> item_dist(0, catalog.size() - 1);
    std::uniform_int_distribution<int> qty_dist(1, 5);

    int order_id = 1;
    while (true) {
        const auto& product = catalog[item_dist(rng)];
        int qty = qty_dist(rng);

        // Формат сообщения: id:товар:цена:количество
        std::string payload = std::to_string(order_id) + ":" +
                              product.name + ":" +
                              std::to_string(product.price) + ":" +
                              std::to_string(qty);

        auto* reply = (redisReply*)redisCommand(c, "RPUSH orders %s", payload.c_str());
        if (reply) {
            std::lock_guard<std::mutex> lock(log_mtx);
            std::cout << "[PRODUCER] New order #" << order_id
                      << " (" << product.name << " x" << qty << ")" << std::endl;
            freeReplyObject(reply);
        }

        order_id++;
        std::this_thread::sleep_for(std::chrono::milliseconds(800));
    }

    redisFree(c);
    return 0;
}