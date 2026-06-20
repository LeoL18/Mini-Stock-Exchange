#include "store.h"

#include <stdexcept>

Store::Store(const std::string& path) {
    if (sqlite3_open(path.c_str(), &db_) != SQLITE_OK)
        throw std::runtime_error("Cannot open SQLite: " + path);
    exec("PRAGMA journal_mode=WAL;");
    exec("PRAGMA synchronous=NORMAL;");
    init_schema();
}

Store::~Store() {
    if (db_) sqlite3_close(db_);
}

void Store::exec(const std::string& sql) {
    char* err = nullptr;
    if (sqlite3_exec(db_, sql.c_str(), nullptr, nullptr, &err) != SQLITE_OK) {
        std::string msg = err ? err : "unknown";
        sqlite3_free(err);
        throw std::runtime_error("SQL error: " + msg + "\nSQL: " + sql);
    }
}

bool Store::column_exists(const std::string& table, const std::string& column) {
    sqlite3_stmt* stmt = nullptr;
    const std::string sql = "PRAGMA table_info(" + table + ")";
    if (sqlite3_prepare_v2(db_, sql.c_str(), -1, &stmt, nullptr) != SQLITE_OK) {
        return false;
    }

    bool found = false;
    while (sqlite3_step(stmt) == SQLITE_ROW) {
        const char* name = reinterpret_cast<const char*>(sqlite3_column_text(stmt, 1));
        if (name && column == name) {
            found = true;
            break;
        }
    }
    sqlite3_finalize(stmt);
    return found;
}

void Store::init_schema() {
    exec(R"(
        CREATE TABLE IF NOT EXISTS markets (
            id         INTEGER PRIMARY KEY,
            ticker     TEXT UNIQUE NOT NULL,
            last_price REAL DEFAULT 0,
            created_at INTEGER NOT NULL
        );
        CREATE TABLE IF NOT EXISTS orders (
            id          INTEGER PRIMARY KEY,
            market_id   INTEGER NOT NULL,
            side        INTEGER NOT NULL,
            type        INTEGER NOT NULL,
            price       REAL    NOT NULL,
            trigger     REAL    NOT NULL DEFAULT 0,
            qty         REAL    NOT NULL,
            filled_qty  REAL    NOT NULL DEFAULT 0,
            status      INTEGER NOT NULL DEFAULT 0,
            ts          INTEGER NOT NULL
        );
        CREATE TABLE IF NOT EXISTS trades (
            id            INTEGER PRIMARY KEY AUTOINCREMENT,
            market_id     INTEGER NOT NULL,
            buy_order_id  INTEGER NOT NULL,
            sell_order_id INTEGER NOT NULL,
            price         REAL    NOT NULL,
            qty           REAL    NOT NULL,
            ts            INTEGER NOT NULL
        );
        CREATE INDEX IF NOT EXISTS idx_orders_market ON orders(market_id, status);
        CREATE INDEX IF NOT EXISTS idx_trades_market ON trades(market_id, ts DESC);
    )");

}

MarketId Store::create_market(const std::string& ticker) {
    sqlite3_stmt* stmt;
    const char* sql = "INSERT INTO markets(ticker, last_price, created_at) VALUES(?,?,?)";
    sqlite3_prepare_v2(db_, sql, -1, &stmt, nullptr);
    sqlite3_bind_text(stmt, 1, ticker.c_str(), -1, SQLITE_TRANSIENT);
    sqlite3_bind_double(stmt, 2, 0.0);
    sqlite3_bind_int64(stmt, 3, now_ms());
    MarketId id = 0;
    if (sqlite3_step(stmt) == SQLITE_DONE) {
        id = static_cast<MarketId>(sqlite3_last_insert_rowid(db_));
    }
    sqlite3_finalize(stmt);
    return id;
}

void Store::update_market_last_price(MarketId mid, double last_price) {
    sqlite3_stmt* stmt;
    const char* sql = "UPDATE markets SET last_price=? WHERE id=?";
    sqlite3_prepare_v2(db_, sql, -1, &stmt, nullptr);
    sqlite3_bind_double(stmt, 1, last_price);
    sqlite3_bind_int64(stmt, 2, static_cast<sqlite3_int64>(mid));
    sqlite3_step(stmt);
    sqlite3_finalize(stmt);
}

std::vector<Market> Store::list_markets() {
    std::vector<Market> out;
    sqlite3_stmt* stmt;
    sqlite3_prepare_v2(db_,
        "SELECT id, ticker, last_price, created_at FROM markets ORDER BY id", -1, &stmt, nullptr);
    while (sqlite3_step(stmt) == SQLITE_ROW) {
        Market m;
        m.id         = sqlite3_column_int64(stmt, 0);
        m.ticker     = reinterpret_cast<const char*>(sqlite3_column_text(stmt, 1));
        m.last_price = sqlite3_column_double(stmt, 2);
        m.created_at = sqlite3_column_int64(stmt, 3);
        out.push_back(m);
    }
    sqlite3_finalize(stmt);
    return out;
}

OrderId Store::save_order(const Order& o) {
    sqlite3_stmt* stmt;
    const char* sql =
        "INSERT INTO orders(id,market_id,side,type,price,trigger,qty,filled_qty,status,ts)"
        " VALUES(?,?,?,?,?,?,?,?,?,?)";
    sqlite3_prepare_v2(db_, sql, -1, &stmt, nullptr);
    sqlite3_bind_int64(stmt, 1, static_cast<sqlite3_int64>(o.id));
    sqlite3_bind_int64(stmt, 2, static_cast<sqlite3_int64>(o.market_id));
    sqlite3_bind_int(stmt,  3, static_cast<int>(o.side));
    sqlite3_bind_int(stmt,  4, static_cast<int>(o.type));
    sqlite3_bind_double(stmt,5, o.price);
    sqlite3_bind_double(stmt,6, o.trigger);
    sqlite3_bind_double(stmt,7, o.qty);
    sqlite3_bind_double(stmt,8, o.filled_qty);
    sqlite3_bind_int(stmt,  9, static_cast<int>(o.status));
    sqlite3_bind_int64(stmt,10, o.ts);
    OrderId id = 0;
    if (sqlite3_step(stmt) == SQLITE_DONE)
        id = o.id;
    sqlite3_finalize(stmt);
    return id;
}

void Store::update_order(const Order& o) {
    sqlite3_stmt* stmt;
    const char* sql =
        "UPDATE orders SET filled_qty=?, status=? WHERE id=?";
    sqlite3_prepare_v2(db_, sql, -1, &stmt, nullptr);
    sqlite3_bind_double(stmt, 1, o.filled_qty);
    sqlite3_bind_int(stmt,   2, static_cast<int>(o.status));
    sqlite3_bind_int64(stmt, 3, static_cast<sqlite3_int64>(o.id));
    sqlite3_step(stmt);
    sqlite3_finalize(stmt);
}

std::vector<Order> Store::open_orders(MarketId mid) {
    std::vector<Order> out;
    sqlite3_stmt* stmt;
    const char* sql =
        "SELECT id,market_id,side,type,price,trigger,qty,filled_qty,status,ts"
        " FROM orders WHERE market_id=? AND status IN (0,1) ORDER BY ts";
    sqlite3_prepare_v2(db_, sql, -1, &stmt, nullptr);
    sqlite3_bind_int64(stmt, 1, static_cast<sqlite3_int64>(mid));
    while (sqlite3_step(stmt) == SQLITE_ROW) {
        Order o;
        o.id         = sqlite3_column_int64(stmt, 0);
        o.market_id  = sqlite3_column_int64(stmt, 1);
        o.side       = static_cast<Side>(sqlite3_column_int(stmt, 2));
        o.type       = static_cast<OrderType>(sqlite3_column_int(stmt, 3));
        o.price      = sqlite3_column_double(stmt, 4);
        o.trigger    = sqlite3_column_double(stmt, 5);
        o.qty        = sqlite3_column_double(stmt, 6);
        o.filled_qty = sqlite3_column_double(stmt, 7);
        o.status     = static_cast<OrderStatus>(sqlite3_column_int(stmt, 8));
        o.ts         = sqlite3_column_int64(stmt, 9);
        out.push_back(o);
    }
    sqlite3_finalize(stmt);
    return out;
}

void Store::save_trade(const Trade& t) {
    sqlite3_stmt* stmt;
    const char* sql =
        "INSERT INTO trades(market_id,buy_order_id,sell_order_id,price,qty,ts)"
        " VALUES(?,?,?,?,?,?)";
    sqlite3_prepare_v2(db_, sql, -1, &stmt, nullptr);
    sqlite3_bind_int64(stmt, 1, static_cast<sqlite3_int64>(t.market_id));
    sqlite3_bind_int64(stmt, 2, static_cast<sqlite3_int64>(t.buy_order_id));
    sqlite3_bind_int64(stmt, 3, static_cast<sqlite3_int64>(t.sell_order_id));
    sqlite3_bind_double(stmt,4, t.price);
    sqlite3_bind_double(stmt,5, t.qty);
    sqlite3_bind_int64(stmt, 6, t.ts);
    sqlite3_step(stmt);
    sqlite3_finalize(stmt);
}

std::vector<Trade> Store::recent_trades(MarketId mid, int limit) {
    std::vector<Trade> out;
    sqlite3_stmt* stmt;
    const char* sql =
        "SELECT market_id,buy_order_id,sell_order_id,price,qty,ts"
        " FROM trades WHERE market_id=? ORDER BY ts DESC LIMIT ?";
    sqlite3_prepare_v2(db_, sql, -1, &stmt, nullptr);
    sqlite3_bind_int64(stmt, 1, static_cast<sqlite3_int64>(mid));
    sqlite3_bind_int(stmt,   2, limit);
    while (sqlite3_step(stmt) == SQLITE_ROW) {
        Trade t;
        t.market_id     = sqlite3_column_int64(stmt, 0);
        t.buy_order_id  = sqlite3_column_int64(stmt, 1);
        t.sell_order_id = sqlite3_column_int64(stmt, 2);
        t.price         = sqlite3_column_double(stmt, 3);
        t.qty           = sqlite3_column_double(stmt, 4);
        t.ts            = sqlite3_column_int64(stmt, 5);
        out.push_back(t);
    }
    sqlite3_finalize(stmt);
    return out;
}

OrderId Store::next_order_id() {
    sqlite3_stmt* stmt;
    sqlite3_prepare_v2(db_, "SELECT COALESCE(MAX(id),0)+1 FROM orders", -1, &stmt, nullptr);
    OrderId id = 1;
    if (sqlite3_step(stmt) == SQLITE_ROW) id = sqlite3_column_int64(stmt, 0);
    sqlite3_finalize(stmt);
    return id;
}

MarketId Store::next_market_id() {
    sqlite3_stmt* stmt;
    sqlite3_prepare_v2(db_, "SELECT COALESCE(MAX(id),0)+1 FROM markets", -1, &stmt, nullptr);
    MarketId id = 1;
    if (sqlite3_step(stmt) == SQLITE_ROW) id = sqlite3_column_int64(stmt, 0);
    sqlite3_finalize(stmt);
    return id;
}
