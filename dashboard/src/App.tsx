import { useState, type FormEvent } from "react";
import { CandleChart } from "./CandleChart";
import { useMarketFeed } from "./useMarketFeed";

export function App() {
  const { apiBase, book, trades, openOrders, metrics, wsConnected, refreshRest } = useMarketFeed();

  const [side, setSide] = useState<"buy" | "sell">("buy");
  const [orderType, setOrderType] = useState<"limit" | "market">("limit");
  const [price, setPrice] = useState<string>("10000");
  const [quantity, setQuantity] = useState<string>("10");
  const [statusMsg, setStatusMsg] = useState<string>("");
  const [submitting, setSubmitting] = useState(false);

  const handleSubmitOrder = async (e: FormEvent) => {
    e.preventDefault();
    setStatusMsg("");
    const qty = Number(quantity);
    const px = Number(price);

    if (!Number.isInteger(qty) || qty <= 0) {
      setStatusMsg("Quantity must be a positive integer");
      return;
    }
    if (orderType === "limit" && (!Number.isInteger(px) || px <= 0)) {
      setStatusMsg("Limit price (ticks) must be a positive integer");
      return;
    }

    setSubmitting(true);
    try {
      const payload: { side: string; type: string; quantity: number; price?: number } = {
        side,
        type: orderType,
        quantity: qty,
      };
      if (orderType === "limit") payload.price = px;

      const res = await fetch(`${apiBase}/orders`, {
        method: "POST",
        headers: { "Content-Type": "application/json" },
        body: JSON.stringify(payload),
      });
      const data = await res.json();
      if (!res.ok) {
        setStatusMsg(`Error (${res.status}): ${data.error ?? "rejected"}`);
      } else {
        setStatusMsg(
          `Order #${data.order_id} accepted — filled ${data.filled_quantity}/${data.quantity} (${(data.trades ?? []).length} trades)`
        );
        await refreshRest();
      }
    } catch {
      setStatusMsg("Network error submitting order");
    } finally {
      setSubmitting(false);
    }
  };

  const handleCancelOrder = async (orderId: number) => {
    try {
      const res = await fetch(`${apiBase}/orders/${orderId}`, { method: "DELETE" });
      if (res.ok) {
        setStatusMsg(`Cancelled order #${orderId}`);
        await refreshRest();
      }
    } catch {
      setStatusMsg(`Failed to cancel #${orderId}`);
    }
  };

  // Display asks with highest ask at top and lowest (best) ask right above the spread
  const asksDesc = [...book.asks].slice(0, 8).reverse();
  const bidsTop = book.bids.slice(0, 8);
  const maxAskQty = Math.max(1, ...asksDesc.map((a) => a.quantity));
  const maxBidQty = Math.max(1, ...bidsTop.map((b) => b.quantity));

  const midPrice =
    book.best_bid !== null && book.best_ask !== null
      ? ((book.best_bid + book.best_ask) / 2).toFixed(1)
      : "—";

  return (
    <div className="page">
      <header className="topbar">
        <div>
          <h1>LOB Exchange</h1>
          <span className="subtitle">C++20 Single-Writer Matching Engine · Integer Ticks · WAL</span>
        </div>
        <div className="pill-row">
          <span className={`pill ${wsConnected ? "pill-ok" : "pill-warn"}`}>
            {wsConnected ? "WS LIVE" : "WS RECONNECTING"}
          </span>
          <span className="pill">Mid: {midPrice}</span>
          <span className="pill">Spread: {book.spread ?? "—"}</span>
        </div>
      </header>

      <section className="metrics-grid">
        <div className="card metric">
          <span className="label">Throughput</span>
          <strong className="value">{metrics ? `${metrics.orders_per_sec.toFixed(0)}/s` : "—"}</strong>
          <span className="hint">Total orders: {metrics?.total_orders ?? 0}</span>
        </div>
        <div className="card metric">
          <span className="label">Engine Latency (p50 / p99)</span>
          <strong className="value">
            {metrics ? `${metrics.latency_us.p50.toFixed(1)} / ${metrics.latency_us.p99.toFixed(1)} µs` : "—"}
          </strong>
          <span className="hint">p95: {metrics ? `${metrics.latency_us.p95.toFixed(1)} µs` : "—"}</span>
        </div>
        <div className="card metric">
          <span className="label">Resting Orders</span>
          <strong className="value">{book.order_count}</strong>
          <span className="hint">Queue depth: {metrics?.queue_depth ?? 0}</span>
        </div>
        <div className="card metric">
          <span className="label">Trades / WAL Seq</span>
          <strong className="value">{metrics?.total_trades ?? 0}</strong>
          <span className="hint">WAL seq: {metrics?.last_wal_seq ?? 0}</span>
        </div>
      </section>

      <main className="main-grid">
        <div className="card">
          <div className="card-header">
            <h2>Order Book Depth (Ticks)</h2>
            <span className="hint">Best Bid {book.best_bid ?? "—"} · Best Ask {book.best_ask ?? "—"}</span>
          </div>

          <div className="book-cols">
            <div>
              <div className="col-title ask-text">Asks (Sells)</div>
              <div className="ladder-head">
                <span>Price</span>
                <span>Qty</span>
              </div>
              {asksDesc.length === 0 ? (
                <div className="empty">No resting asks</div>
              ) : (
                asksDesc.map((lvl) => (
                  <div
                    key={`ask-${lvl.price}`}
                    className="ladder-row ask-row"
                    style={{
                      backgroundSize: `${Math.min(100, (lvl.quantity / maxAskQty) * 100)}% 100%`,
                    }}
                  >
                    <span className="ask-text mono">{lvl.price}</span>
                    <span className="mono">{lvl.quantity}</span>
                  </div>
                ))
              )}
            </div>

            <div>
              <div className="col-title bid-text">Bids (Buys)</div>
              <div className="ladder-head">
                <span>Price</span>
                <span>Qty</span>
              </div>
              {bidsTop.length === 0 ? (
                <div className="empty">No resting bids</div>
              ) : (
                bidsTop.map((lvl) => (
                  <div
                    key={`bid-${lvl.price}`}
                    className="ladder-row bid-row"
                    style={{
                      backgroundSize: `${Math.min(100, (lvl.quantity / maxBidQty) * 100)}% 100%`,
                    }}
                  >
                    <span className="bid-text mono">{lvl.price}</span>
                    <span className="mono">{lvl.quantity}</span>
                  </div>
                ))
              )}
            </div>
          </div>
        </div>

        <div className="stack">
          <div className="card">
            <div className="card-header">
              <h2>Price Action (2s Candles)</h2>
              <span className="hint">Live trade stream</span>
            </div>
            <CandleChart trades={trades} bucketSeconds={2} />
          </div>

          <div className="card">
            <div className="card-header">
              <h2>Trade Tape</h2>
              <span className="hint">{trades.length} recent fills</span>
            </div>
            <div className="table-wrap">
              <table>
                <thead>
                  <tr>
                    <th>Seq</th>
                    <th>Price</th>
                    <th>Qty</th>
                    <th>Taker</th>
                    <th>Maker</th>
                  </tr>
                </thead>
                <tbody>
                  {trades.length === 0 ? (
                    <tr>
                      <td colSpan={5} className="empty">Waiting for trades...</td>
                    </tr>
                  ) : (
                    trades.slice(0, 15).map((t) => (
                      <tr key={t.seq}>
                        <td className="mono">#{t.seq}</td>
                        <td className="mono bid-text">{t.price}</td>
                        <td className="mono">{t.quantity}</td>
                        <td className="mono">#{t.taker_id}</td>
                        <td className="mono">#{t.maker_id}</td>
                      </tr>
                    ))
                  )}
                </tbody>
              </table>
            </div>
          </div>
        </div>

        <div className="stack">
          <div className="card">
            <div className="card-header">
              <h2>Submit Order</h2>
            </div>
            <form onSubmit={handleSubmitOrder} className="order-form">
              <div className="seg-row">
                <button
                  type="button"
                  className={side === "buy" ? "seg-btn active-buy" : "seg-btn"}
                  onClick={() => setSide("buy")}
                >
                  Buy
                </button>
                <button
                  type="button"
                  className={side === "sell" ? "seg-btn active-sell" : "seg-btn"}
                  onClick={() => setSide("sell")}
                >
                  Sell
                </button>
              </div>

              <div className="field-row">
                <label>
                  Type
                  <select
                    value={orderType}
                    onChange={(e) => setOrderType(e.target.value as "limit" | "market")}
                  >
                    <option value="limit">Limit</option>
                    <option value="market">Market</option>
                  </select>
                </label>

                <label>
                  Qty
                  <input
                    type="number"
                    min={1}
                    step={1}
                    value={quantity}
                    onChange={(e) => setQuantity(e.target.value)}
                  />
                </label>
              </div>

              {orderType === "limit" && (
                <label>
                  Price (integer ticks)
                  <input
                    type="number"
                    min={1}
                    step={1}
                    value={price}
                    onChange={(e) => setPrice(e.target.value)}
                  />
                </label>
              )}

              <button type="submit" className="submit-btn" disabled={submitting}>
                {submitting ? "Sending..." : `Place ${side.toUpperCase()} ${orderType.toUpperCase()}`}
              </button>

              {statusMsg && <div className="status-msg">{statusMsg}</div>}
            </form>
          </div>

          <div className="card">
            <div className="card-header">
              <h2>Open Orders</h2>
              <span className="hint">{openOrders.length} resting</span>
            </div>
            <div className="table-wrap">
              <table>
                <thead>
                  <tr>
                    <th>ID</th>
                    <th>Side</th>
                    <th>Price</th>
                    <th>Qty</th>
                    <th></th>
                  </tr>
                </thead>
                <tbody>
                  {openOrders.length === 0 ? (
                    <tr>
                      <td colSpan={5} className="empty">No open orders</td>
                    </tr>
                  ) : (
                    openOrders.slice(0, 12).map((o) => (
                      <tr key={o.id}>
                        <td className="mono">#{o.id}</td>
                        <td className={o.side === "buy" ? "bid-text" : "ask-text"}>
                          {o.side.toUpperCase()}
                        </td>
                        <td className="mono">{o.price}</td>
                        <td className="mono">{o.quantity}</td>
                        <td>
                          <button
                            type="button"
                            className="cancel-btn"
                            onClick={() => handleCancelOrder(o.id)}
                          >
                            Cancel
                          </button>
                        </td>
                      </tr>
                    ))
                  )}
                </tbody>
              </table>
            </div>
          </div>
        </div>
      </main>
    </div>
  );
}
