import { useEffect, useRef } from "react";
import {
  ColorType,
  createChart,
  type CandlestickData,
  type IChartApi,
  type ISeriesApi,
  type UTCTimestamp,
} from "lightweight-charts";
import type { TradeEvent } from "./types";

interface CandleChartProps {
  trades: TradeEvent[];
  bucketSeconds?: number;
}

function buildCandles(trades: TradeEvent[], bucketSec: number): CandlestickData<UTCTimestamp>[] {
  if (trades.length === 0) return [];
  // trades arrive newest-first; sort ascending by seq/time for OHLC aggregation
  const ordered = [...trades].sort((a, b) => a.seq - b.seq);
  const buckets = new Map<number, CandlestickData<UTCTimestamp>>();

  for (const t of ordered) {
    const sec = Math.floor((t.ts_ms || Date.now()) / 1000);
    const bucketTime = (Math.floor(sec / bucketSec) * bucketSec) as UTCTimestamp;
    const px = Number(t.price);
    const existing = buckets.get(bucketTime);
    if (!existing) {
      buckets.set(bucketTime, {
        time: bucketTime,
        open: px,
        high: px,
        low: px,
        close: px,
      });
    } else {
      existing.high = Math.max(existing.high, px);
      existing.low = Math.min(existing.low, px);
      existing.close = px;
    }
  }

  return Array.from(buckets.values()).sort((a, b) => Number(a.time) - Number(b.time));
}

export function CandleChart({ trades, bucketSeconds = 2 }: CandleChartProps) {
  const containerRef = useRef<HTMLDivElement | null>(null);
  const chartRef = useRef<IChartApi | null>(null);
  const seriesRef = useRef<ISeriesApi<"Candlestick"> | null>(null);

  useEffect(() => {
    const el = containerRef.current;
    if (!el) return;

    const chart = createChart(el, {
      width: el.clientWidth || 640,
      height: 250,
      layout: {
        background: { type: ColorType.Solid, color: "#0b101b" },
        textColor: "#94a3b8",
      },
      grid: {
        vertLines: { color: "#1e293b" },
        horzLines: { color: "#1e293b" },
      },
      rightPriceScale: {
        borderColor: "#334155",
      },
      timeScale: {
        borderColor: "#334155",
        timeVisible: true,
        secondsVisible: true,
      },
    });

    const series = chart.addCandlestickSeries({
      upColor: "#10b981",
      downColor: "#ef4444",
      borderVisible: false,
      wickUpColor: "#10b981",
      wickDownColor: "#ef4444",
    });

    chartRef.current = chart;
    seriesRef.current = series;

    const ro = new ResizeObserver(() => {
      if (containerRef.current && chartRef.current) {
        chartRef.current.applyOptions({ width: containerRef.current.clientWidth });
      }
    });
    ro.observe(el);

    return () => {
      ro.disconnect();
      chart.remove();
      chartRef.current = null;
      seriesRef.current = null;
    };
  }, []);

  useEffect(() => {
    if (!seriesRef.current) return;
    const candles = buildCandles(trades, bucketSeconds);
    seriesRef.current.setData(candles);
    if (candles.length > 0 && chartRef.current) {
      chartRef.current.timeScale().scrollToRealTime();
    }
  }, [trades, bucketSeconds]);

  return <div ref={containerRef} className="chart-box" />;
}
