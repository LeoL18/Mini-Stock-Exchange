#include "App.h"
#include "market_manager.h"
#include "store.h"

#include <algorithm>
#include <fstream>
#include <iostream>
#include <mutex>
#include <set>
#include <sstream>
#include <string>
#include <unordered_map>
#include <vector>

struct WsData {
    std::set<MarketId> subscriptions;
};

static std::unordered_map<MarketId, std::set<uWS::WebSocket<false, true, WsData>*>> subs;
static std::mutex subs_mutex;

static std::string escape_json(const std::string& value) {
    std::string out;
    out.reserve(value.size() + 8);
    for (char ch : value) {
        switch (ch) {
            case '\\': out += "\\\\"; break;
            case '"': out += "\\\""; break;
            case '\b': out += "\\b"; break;
            case '\f': out += "\\f"; break;
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            case '\t': out += "\\t"; break;
            default: out.push_back(ch); break;
        }
    }
    return out;
}

static std::string load_file(const std::string& path) {
    std::ifstream file(path, std::ios::binary);
    if (!file) {
        return {};
    }
    std::ostringstream buffer;
    buffer << file.rdbuf();
    return buffer.str();
}

static std::string extract_string_field(const std::string& raw, const std::string& key, const std::string& def = {}) {
    const std::string pattern = "\"" + key + "\"";
    const auto key_pos = raw.find(pattern);
    if (key_pos == std::string::npos) return def;
    const auto colon_pos = raw.find(':', key_pos + pattern.size());
    if (colon_pos == std::string::npos) return def;
    const auto start_quote = raw.find('"', colon_pos + 1);
    if (start_quote == std::string::npos) return def;
    const auto end_quote = raw.find('"', start_quote + 1);
    if (end_quote == std::string::npos) return def;
    return raw.substr(start_quote + 1, end_quote - start_quote - 1);
}

static double extract_number_field(const std::string& raw, const std::string& key, double def = 0.0) {
    const std::string pattern = "\"" + key + "\"";
    const auto key_pos = raw.find(pattern);
    if (key_pos == std::string::npos) return def;
    const auto colon_pos = raw.find(':', key_pos + pattern.size());
    if (colon_pos == std::string::npos) return def;
    auto start = raw.find_first_of("-0123456789", colon_pos + 1);
    if (start == std::string::npos) return def;
    auto end = raw.find_first_not_of("0123456789+-.eE", start);
    return std::stod(raw.substr(start, end - start));
}

static MarketId extract_market_id(const std::string& raw, MarketId def = 0) {
    return static_cast<MarketId>(extract_number_field(raw, "market_id", static_cast<double>(def)));
}

static std::string markets_json(const std::vector<Market>& markets) {
    std::string out = R"({"event":"markets","markets":[)";
    for (size_t i = 0; i < markets.size(); ++i) {
        if (i) out.push_back(',');
        out += R"({"id":)";
        out += std::to_string(markets[i].id);
        out += R"(,"ticker":")";
        out += escape_json(markets[i].ticker);
        out += R"(","last_price":)";
        out += std::to_string(markets[i].last_price);
        out.push_back('}');
    }
    out += "]}";
    return out;
}

static std::string trades_json(MarketId market_id, const std::vector<Trade>& trades) {
    std::string out = R"({"event":"trade_history","market_id":)";
    out += std::to_string(market_id);
    out += R"(,"trades":[)";
    for (size_t i = 0; i < trades.size(); ++i) {
        if (i) out.push_back(',');
        out += R"({"price":)";
        out += std::to_string(trades[i].price);
        out += R"(,"qty":)";
        out += std::to_string(trades[i].qty);
        out += R"(,"ts":)";
        out += std::to_string(trades[i].ts);
        out.push_back('}');
    }
    out += "]}";
    return out;
}

static std::string error_json(const std::string& message) {
    return std::string("{\"error\":\"") + escape_json(message) + "\"}";
}

static void broadcast_to_market(MarketId market_id, const std::string& payload) {
    std::vector<uWS::WebSocket<false, true, WsData>*> targets;
    {
        std::lock_guard<std::mutex> lock(subs_mutex);
        auto it = subs.find(market_id);
        if (it != subs.end()) {
            targets.assign(it->second.begin(), it->second.end());
        }
    }

    for (auto* ws : targets) {
        if (ws) {
            ws->send(payload, uWS::OpCode::TEXT);
        }
    }
}

int main(int argc, char** argv) {
    int port = 9001;
    if (argc > 1) {
        port = std::stoi(argv[1]);
    }

    const std::string frontend_html = []() {
        std::string html = load_file("index.html");
        if (!html.empty()) {
            return html;
        }
        return std::string(R"(
<!DOCTYPE html>
<html>
<head><meta charset="utf-8"><title>Exchange</title></head>
<body><p>index.html is missing.</p></body>
</html>
)");
    }();

    Store store("exchange.db");
    MarketManager mgr(store);

    uWS::App()
        .ws<WsData>("/*", {
            .compression = uWS::SHARED_COMPRESSOR,
            .maxPayloadLength = 64 * 1024,
            .open = [](auto* ws) {
                std::cout << "[ws] client connected\n";
                (void)ws;
            },
            .message = [&](auto* ws, std::string_view raw, uWS::OpCode) {
                try {
                    const std::string message(raw);
                    const std::string action = extract_string_field(message, "action");
                    WsData& user = *ws->getUserData();

                    if (action == "list_markets") {
                        ws->send(markets_json(mgr.list_markets()), uWS::OpCode::TEXT);
                        return;
                    }

                    if (action == "create_market") {
                        const std::string ticker = extract_string_field(message, "ticker");
                        if (ticker.empty()) {
                            ws->send(error_json("ticker required"), uWS::OpCode::TEXT);
                            return;
                        }
                        const MarketId market_id = mgr.create_market(ticker);
                        if (!market_id) {
                            ws->send(error_json("ticker already exists"), uWS::OpCode::TEXT);
                            return;
                        }
                        std::string payload = R"({"event":"market_created","market_id":)";
                        payload += std::to_string(market_id);
                        payload += R"(,"ticker":")";
                        payload += escape_json(ticker);
                        payload += "\"}";
                        ws->send(payload, uWS::OpCode::TEXT);
                        return;
                    }

                    if (action == "subscribe") {
                        const MarketId market_id = extract_market_id(message);
                        auto snapshot = mgr.book_snapshot(market_id);
                        if (snapshot.payload == "{}") {
                            ws->send(error_json("market not found"), uWS::OpCode::TEXT);
                            return;
                        }

                        {
                            std::lock_guard<std::mutex> lock(subs_mutex);
                            user.subscriptions.insert(market_id);
                            subs[market_id].insert(ws);
                        }

                        ws->send(snapshot.payload, uWS::OpCode::TEXT);
                        ws->send(trades_json(market_id, mgr.recent_trades(market_id)), uWS::OpCode::TEXT);
                        return;
                    }

                    if (action == "unsubscribe") {
                        const MarketId market_id = extract_market_id(message);
                        {
                            std::lock_guard<std::mutex> lock(subs_mutex);
                            user.subscriptions.erase(market_id);
                            auto it = subs.find(market_id);
                            if (it != subs.end()) {
                                it->second.erase(ws);
                                if (it->second.empty()) {
                                    subs.erase(it);
                                }
                            }
                        }
                        return;
                    }

                    if (action == "place_order") {
                        Order order;
                        order.market_id = extract_market_id(message);
                        order.qty = extract_number_field(message, "qty");
                        order.price = extract_number_field(message, "price");
                        const std::string side = extract_string_field(message, "side", "buy");
                        const std::string type = extract_string_field(message, "type", "limit");
                        const double stop_loss = extract_number_field(message, "stop_loss");
                        const double take_profit = extract_number_field(message, "take_profit");

                        if (order.market_id == 0) {
                            ws->send(error_json("market_id required"), uWS::OpCode::TEXT);
                            return;
                        }
                        if (order.qty <= 0.0) {
                            ws->send(error_json("qty must be positive"), uWS::OpCode::TEXT);
                            return;
                        }

                        order.side = (side == "sell") ? Side::Sell : Side::Buy;
                        if (type == "market") {
                            order.type = OrderType::Market;
                        } else if (type == "stop_loss") {
                            order.type = OrderType::StopLoss;
                        } else if (type == "take_profit") {
                            order.type = OrderType::TakeProfit;
                        } else {
                            order.type = OrderType::Limit;
                        }

                        std::vector<MarketEvent> events = mgr.submit_order(order);
                        auto submit_protective = [&](OrderType attached_type, double trigger_price) {
                            if (trigger_price <= 0.0) {
                                return;
                            }

                            Order attached;
                            attached.market_id = order.market_id;
                            attached.side = (order.side == Side::Buy) ? Side::Sell : Side::Buy;
                            attached.type = attached_type;
                            attached.price = trigger_price;
                            attached.trigger = trigger_price;
                            attached.qty = order.qty;
                            attached.status = OrderStatus::Open;

                            const auto attached_events = mgr.submit_order(attached);
                            events.insert(events.end(), attached_events.begin(), attached_events.end());
                        };

                        if (stop_loss > 0.0) {
                            submit_protective(OrderType::StopLoss, stop_loss);
                        }
                        if (take_profit > 0.0) {
                            submit_protective(OrderType::TakeProfit, take_profit);
                        }

                        for (const auto& event : events) {
                            if (event.type == MarketEvent::Type::Error) {
                                ws->send(event.payload, uWS::OpCode::TEXT);
                                continue;
                            }

                            if (event.type == MarketEvent::Type::Trade ||
                                event.type == MarketEvent::Type::BookUpdate ||
                                event.type == MarketEvent::Type::StopTriggered ||
                                event.type == MarketEvent::Type::OrderAck) {
                                broadcast_to_market(event.market_id, event.payload);
                            }

                            if ((event.type == MarketEvent::Type::OrderAck ||
                                 event.type == MarketEvent::Type::StopTriggered) &&
                                user.subscriptions.find(event.market_id) == user.subscriptions.end()) {
                                ws->send(event.payload, uWS::OpCode::TEXT);
                            }
                        }
                        return;
                    }

                    if (action == "cancel_order") {
                        const MarketId market_id = extract_market_id(message);
                        const OrderId order_id = static_cast<OrderId>(extract_number_field(message, "order_id"));
                        const auto event = mgr.cancel_order(market_id, order_id);
                        if (event.type != MarketEvent::Type::Error) {
                            broadcast_to_market(market_id, event.payload);
                        } else {
                            ws->send(event.payload, uWS::OpCode::TEXT);
                        }
                        return;
                    }

                    ws->send(error_json("unknown action"), uWS::OpCode::TEXT);
                } catch (const std::exception& ex) {
                    ws->send(error_json(ex.what()), uWS::OpCode::TEXT);
                }
            },
            .close = [](auto* ws, int, std::string_view) {
                std::lock_guard<std::mutex> lock(subs_mutex);
                WsData& user = *ws->getUserData();
                for (const auto market_id : user.subscriptions) {
                    auto it = subs.find(market_id);
                    if (it != subs.end()) {
                        it->second.erase(ws);
                        if (it->second.empty()) {
                            subs.erase(it);
                        }
                    }
                }
                std::cout << "[ws] client disconnected\n";
            }
        })
        .get("/*", [frontend_html](auto* res, auto*) {
            res->writeHeader("Content-Type", "text/html; charset=utf-8");
            res->end(frontend_html);
        })
        .listen(port, [port](auto* token) {
            if (token) {
                std::cout << "Exchange server listening on port " << port << "\n";
            } else {
                std::cerr << "Failed to listen on port " << port << "\n";
            }
        })
        .run();

    return 0;
}
