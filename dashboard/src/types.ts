export interface DepthLevel {
  price: number;
  quantity: number;
}

export interface BookSnapshot {
  type?: "book";
  best_bid: number | null;
  best_ask: number | null;
  spread: number | null;
  order_count: number;
  last_trade_seq: number;
  bids: DepthLevel[];
  asks: DepthLevel[];
}

export interface TradeEvent {
  seq: number;
  taker_id: number;
  maker_id: number;
  price: number;
  quantity: number;
  ts_ms: number;
}

export interface OpenOrder {
  id: number;
  side: "buy" | "sell";
  price: number;
  quantity: number;
}

export interface EngineMetrics {
  orders_per_sec: number;
  total_orders: number;
  total_cancels: number;
  commands_processed: number;
  total_trades: number;
  active_orders: number;
  queue_depth: number;
  last_wal_seq: number;
  ws_clients: number;
  uptime_sec: number;
  latency_us: {
    p50: number;
    p95: number;
    p99: number;
    samples: number;
  };
}
