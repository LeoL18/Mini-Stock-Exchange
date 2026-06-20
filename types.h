#pragma once
#include <cstdint>
#include <string>
#include <chrono>

using OrderId   = uint64_t;
using MarketId  = uint64_t;
using Timestamp = int64_t;

enum class Side      { Buy, Sell };
enum class OrderType { Market, Limit, StopLoss, TakeProfit };
enum class OrderStatus { Open, PartiallyFilled, Filled, Cancelled };

inline Timestamp now_ms() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::system_clock::now().time_since_epoch()).count();
}

struct Order {
    OrderId     id          = 0;
    MarketId    market_id   = 0;
    Side        side        = Side::Buy;
    OrderType   type        = OrderType::Limit;
    double      price       = 0.0;   // limit price (0 for market orders)
    double      trigger     = 0.0;   // for stop/tp orders
    double      qty         = 0.0;
    double      filled_qty  = 0.0;
    OrderStatus status      = OrderStatus::Open;
    Timestamp   ts          = 0;
};

struct Trade {
    OrderId   buy_order_id  = 0;
    OrderId   sell_order_id = 0;
    MarketId  market_id     = 0;
    double    price         = 0.0;
    double    qty           = 0.0;
    Timestamp ts            = 0;
};

struct Market {
    MarketId    id          = 0;
    std::string ticker;
    double      last_price  = 0.0;
    Timestamp   created_at  = 0;
};
