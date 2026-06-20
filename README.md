# Mini Stock Exchange

## What It Does

- C++ matching engine with price-time priority
- SQLite persistence for markets, orders, and trades
- WebSocket server for live book and trade updates
- Single-page browser client in `index.html`
- Optional stop-loss and take-profit attachments on new orders

## Build

From the project root:

```powershell
g++ -std=c++20 -O2 main.cpp market_manager.cpp order_book.cpp store.cpp -o exchange.exe -lws2_32 -lsqlite3
```

## Run

```powershell
.\exchange.exe 9001
```

Then open `http://localhost:9001` in a browser.

## Protocol

- `create_market`
- `list_markets`
- `subscribe`
- `place_order`
- `cancel_order`

`place_order` supports optional `stop_loss` and `take_profit` fields alongside normal `market` or `limit` orders.
