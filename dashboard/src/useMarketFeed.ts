import { useCallback, useEffect, useRef, useState } from "react";
import type { BookSnapshot, EngineMetrics, OpenOrder, TradeEvent } from "./types";

const DEFAULT_API_BASE =
  (import.meta.env.VITE_API_URL as string | undefined)?.replace(/\/+$/, "") ||
  "http://127.0.0.1:8080";

function toWsUrl(apiBase: string): string {
  if (apiBase.startsWith("https://")) return apiBase.replace("https://", "wss://") + "/ws";
  if (apiBase.startsWith("http://")) return apiBase.replace("http://", "ws://") + "/ws";
  return `ws://${window.location.hostname}:8080/ws`;
}

export function useMarketFeed(apiBase: string = DEFAULT_API_BASE) {
  const [book, setBook] = useState<BookSnapshot>({
    best_bid: null,
    best_ask: null,
    spread: null,
    order_count: 0,
    last_trade_seq: 0,
    bids: [],
    asks: [],
  });
  const [trades, setTrades] = useState<TradeEvent[]>([]);
  const [openOrders, setOpenOrders] = useState<OpenOrder[]>([]);
  const [metrics, setMetrics] = useState<EngineMetrics | null>(null);
  const [wsConnected, setWsConnected] = useState(false);

  const reconnectTimer = useRef<number | null>(null);
  const unmounted = useRef(false);

  const mergeTrades = useCallback((incoming: TradeEvent[]) => {
    if (!Array.isArray(incoming) || incoming.length === 0) return;
    setTrades((prev) => {
      const bySeq = new Map<number, TradeEvent>();
      for (const item of prev) bySeq.set(item.seq, item);
      for (const item of incoming) bySeq.set(item.seq, item);
      return Array.from(bySeq.values())
        .sort((a, b) => b.seq - a.seq)
        .slice(0, 2000);
    });
  }, []);

  const refreshRest = useCallback(async () => {
    try {
      const [bookRes, ordersRes, tradesRes, metricsRes] = await Promise.all([
        fetch(`${apiBase}/book?depth=12`),
        fetch(`${apiBase}/orders?limit=50`),
        fetch(`${apiBase}/trades?limit=500`),
        fetch(`${apiBase}/metrics`),
      ]);
      if (bookRes.ok) {
        setBook((await bookRes.json()) as BookSnapshot);
      }
      if (ordersRes.ok) {
        const o = (await ordersRes.json()) as { orders: OpenOrder[] };
        setOpenOrders(o.orders ?? []);
      }
      if (tradesRes.ok) {
        const t = (await tradesRes.json()) as { trades: TradeEvent[] };
        mergeTrades(t.trades ?? []);
      }
      if (metricsRes.ok) {
        setMetrics((await metricsRes.json()) as EngineMetrics);
      }
    } catch {
      // Server temporarily unreachable
    }
  }, [apiBase, mergeTrades]);

  useEffect(() => {
    unmounted.current = false;
    refreshRest();

    const connectWs = () => {
      if (unmounted.current) return;
      const ws = new WebSocket(toWsUrl(apiBase));

      ws.onopen = () => {
        if (!unmounted.current) {
          setWsConnected(true);
          refreshRest();
        }
      };

      ws.onmessage = (ev) => {
        if (unmounted.current) return;
        try {
          const msg = JSON.parse(String(ev.data)) as {
            type?: string;
            trades?: TradeEvent[];
          } & Partial<BookSnapshot>;

          if (msg.type === "book") {
            setBook({
              best_bid: msg.best_bid ?? null,
              best_ask: msg.best_ask ?? null,
              spread: msg.spread ?? null,
              order_count: msg.order_count ?? 0,
              last_trade_seq: msg.last_trade_seq ?? 0,
              bids: msg.bids ?? [],
              asks: msg.asks ?? [],
            });
          } else if (msg.type === "trades" && Array.isArray(msg.trades)) {
            mergeTrades(msg.trades);
          }
        } catch {
          // Ignore malformed frame
        }
      };

      ws.onclose = () => {
        if (unmounted.current) return;
        setWsConnected(false);
        reconnectTimer.current = window.setTimeout(connectWs, 1000);
      };

      ws.onerror = () => {
        ws.close();
      };
    };

    connectWs();
    const pollId = window.setInterval(refreshRest, 1000);

    return () => {
      unmounted.current = true;
      window.clearInterval(pollId);
      if (reconnectTimer.current !== null) {
        window.clearTimeout(reconnectTimer.current);
      }
    };
  }, [apiBase, mergeTrades, refreshRest]);

  return { apiBase, book, trades, openOrders, metrics, wsConnected, refreshRest };
}
