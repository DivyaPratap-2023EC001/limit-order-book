#include <gtest/gtest.h>

#include <random>
#include <stdexcept>

#include "lob/order_book.hpp"

using namespace lob;

TEST(OrderBook, RestsWhenNothingCrosses) {
    OrderBook book;
    EXPECT_TRUE(book.add_limit(1, Side::Buy, 100, 10).empty());
    EXPECT_TRUE(book.add_limit(2, Side::Sell, 105, 5).empty());
    EXPECT_EQ(book.best_bid(), 100);
    EXPECT_EQ(book.best_ask(), 105);
    EXPECT_EQ(book.order_count(), 2u);
}

TEST(OrderBook, ExactMatchRemovesRestingOrder) {
    OrderBook book;
    book.add_limit(1, Side::Sell, 100, 10);
    auto trades = book.add_limit(2, Side::Buy, 100, 10);
    ASSERT_EQ(trades.size(), 1u);
    EXPECT_EQ(trades[0].taker_id, 2u);
    EXPECT_EQ(trades[0].maker_id, 1u);
    EXPECT_EQ(trades[0].price, 100);
    EXPECT_EQ(trades[0].quantity, 10u);
    EXPECT_EQ(book.order_count(), 0u);
    EXPECT_FALSE(book.best_ask().has_value());
    EXPECT_FALSE(book.best_bid().has_value());
}

TEST(OrderBook, PartialFillLeavesRestingRemainder) {
    OrderBook book;
    book.add_limit(1, Side::Sell, 100, 10);
    auto trades = book.add_limit(2, Side::Buy, 100, 4);
    ASSERT_EQ(trades.size(), 1u);
    EXPECT_EQ(trades[0].quantity, 4u);
    EXPECT_EQ(book.volume_at(Side::Sell, 100), 6u);
    EXPECT_TRUE(book.contains(1));
    EXPECT_FALSE(book.contains(2));
}

TEST(OrderBook, UnfilledRemainderOfIncomingOrderRests) {
    OrderBook book;
    book.add_limit(1, Side::Sell, 100, 4);
    auto trades = book.add_limit(2, Side::Buy, 100, 10);
    ASSERT_EQ(trades.size(), 1u);
    EXPECT_EQ(trades[0].quantity, 4u);
    EXPECT_FALSE(book.best_ask().has_value());
    EXPECT_EQ(book.best_bid(), 100);
    EXPECT_EQ(book.volume_at(Side::Buy, 100), 6u);
    EXPECT_TRUE(book.contains(2));
}

TEST(OrderBook, TimePriorityWithinALevel) {
    OrderBook book;
    book.add_limit(1, Side::Sell, 100, 5);
    book.add_limit(2, Side::Sell, 100, 5);
    auto trades = book.add_limit(3, Side::Buy, 100, 7);
    ASSERT_EQ(trades.size(), 2u);
    EXPECT_EQ(trades[0].maker_id, 1u);
    EXPECT_EQ(trades[0].quantity, 5u);
    EXPECT_EQ(trades[1].maker_id, 2u);
    EXPECT_EQ(trades[1].quantity, 2u);
    EXPECT_FALSE(book.contains(1));
    EXPECT_TRUE(book.contains(2));
    EXPECT_EQ(book.volume_at(Side::Sell, 100), 3u);
}

TEST(OrderBook, BestPriceFirstAndExecutesAtRestingPrices) {
    OrderBook book;
    book.add_limit(1, Side::Sell, 102, 5);
    book.add_limit(2, Side::Sell, 101, 5);
    auto trades = book.add_limit(3, Side::Buy, 105, 8);
    ASSERT_EQ(trades.size(), 2u);
    EXPECT_EQ(trades[0].maker_id, 2u);
    EXPECT_EQ(trades[0].price, 101);
    EXPECT_EQ(trades[0].quantity, 5u);
    EXPECT_EQ(trades[1].maker_id, 1u);
    EXPECT_EQ(trades[1].price, 102);
    EXPECT_EQ(trades[1].quantity, 3u);
    EXPECT_EQ(book.best_ask(), 102);
    EXPECT_EQ(book.volume_at(Side::Sell, 102), 2u);
    EXPECT_FALSE(book.best_bid().has_value());
}

TEST(OrderBook, LimitOrderDoesNotTradeBeyondItsLimit) {
    OrderBook book;
    book.add_limit(1, Side::Sell, 101, 5);
    book.add_limit(2, Side::Sell, 103, 5);
    auto trades = book.add_limit(3, Side::Buy, 102, 10);
    ASSERT_EQ(trades.size(), 1u);
    EXPECT_EQ(trades[0].maker_id, 1u);
    EXPECT_EQ(trades[0].price, 101);
    EXPECT_EQ(book.best_bid(), 102);
    EXPECT_EQ(book.volume_at(Side::Buy, 102), 5u);
    EXPECT_EQ(book.best_ask(), 103);
}

TEST(OrderBook, SellSideIsSymmetric) {
    OrderBook book;
    book.add_limit(1, Side::Buy, 100, 5);
    book.add_limit(2, Side::Buy, 99, 5);
    auto trades = book.add_limit(3, Side::Sell, 99, 8);
    ASSERT_EQ(trades.size(), 2u);
    EXPECT_EQ(trades[0].maker_id, 1u);
    EXPECT_EQ(trades[0].price, 100);
    EXPECT_EQ(trades[0].quantity, 5u);
    EXPECT_EQ(trades[1].maker_id, 2u);
    EXPECT_EQ(trades[1].price, 99);
    EXPECT_EQ(trades[1].quantity, 3u);
    EXPECT_EQ(book.best_bid(), 99);
    EXPECT_EQ(book.volume_at(Side::Buy, 99), 2u);
    EXPECT_FALSE(book.best_ask().has_value());
}

TEST(OrderBook, MarketOrderSweepsLevelsAndDiscardsRemainder) {
    OrderBook book;
    book.add_limit(1, Side::Sell, 100, 3);
    book.add_limit(2, Side::Sell, 101, 3);
    auto trades = book.add_market(3, Side::Buy, 10);
    ASSERT_EQ(trades.size(), 2u);
    EXPECT_EQ(trades[0].quantity, 3u);
    EXPECT_EQ(trades[1].quantity, 3u);
    EXPECT_EQ(book.order_count(), 0u);
    EXPECT_FALSE(book.contains(3));
}

TEST(OrderBook, MarketOrderOnEmptyBookDoesNothing) {
    OrderBook book;
    EXPECT_TRUE(book.add_market(1, Side::Sell, 5).empty());
    EXPECT_EQ(book.order_count(), 0u);
}

TEST(OrderBook, CancelRemovesOrderAndEmptyLevel) {
    OrderBook book;
    book.add_limit(1, Side::Buy, 100, 5);
    EXPECT_TRUE(book.cancel(1));
    EXPECT_FALSE(book.contains(1));
    EXPECT_FALSE(book.best_bid().has_value());
    EXPECT_EQ(book.order_count(), 0u);
    EXPECT_FALSE(book.cancel(1));    // already gone
    EXPECT_FALSE(book.cancel(999));  // never existed
}

TEST(OrderBook, CancelInTheMiddleKeepsQueueOrder) {
    OrderBook book;
    book.add_limit(1, Side::Sell, 100, 5);
    book.add_limit(2, Side::Sell, 100, 5);
    book.add_limit(3, Side::Sell, 100, 5);
    EXPECT_TRUE(book.cancel(2));
    EXPECT_EQ(book.volume_at(Side::Sell, 100), 10u);
    auto trades = book.add_limit(4, Side::Buy, 100, 10);
    ASSERT_EQ(trades.size(), 2u);
    EXPECT_EQ(trades[0].maker_id, 1u);
    EXPECT_EQ(trades[1].maker_id, 3u);
}

TEST(OrderBook, CancelAfterPartialFillAndCannotCancelFilledOrder) {
    OrderBook book;
    book.add_limit(1, Side::Sell, 100, 10);
    book.add_limit(2, Side::Buy, 100, 4);
    EXPECT_TRUE(book.cancel(1));
    EXPECT_EQ(book.order_count(), 0u);

    book.add_limit(3, Side::Sell, 100, 5);
    book.add_limit(4, Side::Buy, 100, 5);   // fully fills order 3
    EXPECT_FALSE(book.cancel(3));
}

TEST(OrderBook, RejectsInvalidInput) {
    OrderBook book;
    EXPECT_THROW(book.add_limit(1, Side::Buy, 100, 0), std::invalid_argument);
    EXPECT_THROW(book.add_limit(1, Side::Buy, 0, 5), std::invalid_argument);
    book.add_limit(1, Side::Buy, 100, 5);
    EXPECT_THROW(book.add_limit(1, Side::Sell, 200, 5), std::invalid_argument);
}

TEST(OrderBook, BookIsNeverCrossedAfterRandomFlow) {
    std::mt19937_64 rng(12345);
    std::uniform_int_distribution<int> side(0, 1), price(90, 110), qty(1, 20);
    OrderBook book;
    for (OrderId id = 1; id <= 5000; ++id) {
        book.add_limit(id, side(rng) ? Side::Buy : Side::Sell, price(rng), qty(rng));
        auto bid = book.best_bid();
        auto ask = book.best_ask();
        if (bid && ask) {
            ASSERT_LT(*bid, *ask);
        }
    }
}

TEST(OrderBook, DepthListsBestPricesFirstWithTotals) {
    OrderBook book;
    book.add_limit(1, Side::Buy, 100, 5);
    book.add_limit(2, Side::Buy, 100, 3);
    book.add_limit(3, Side::Buy, 99, 4);
    book.add_limit(4, Side::Buy, 98, 7);
    book.add_limit(5, Side::Sell, 102, 6);
    book.add_limit(6, Side::Sell, 101, 2);
    book.add_limit(7, Side::Sell, 101, 1);

    auto bids = book.top_levels(Side::Buy, 2);
    ASSERT_EQ(bids.size(), 2u);
    EXPECT_EQ(bids[0].price, 100);
    EXPECT_EQ(bids[0].quantity, 8u);
    EXPECT_EQ(bids[1].price, 99);
    EXPECT_EQ(bids[1].quantity, 4u);

    auto asks = book.top_levels(Side::Sell, 10);
    ASSERT_EQ(asks.size(), 2u);
    EXPECT_EQ(asks[0].price, 101);
    EXPECT_EQ(asks[0].quantity, 3u);
    EXPECT_EQ(asks[1].price, 102);
    EXPECT_EQ(asks[1].quantity, 6u);
}

TEST(OrderBook, DepthOfEmptyBookOrZeroLevelsIsEmpty) {
    OrderBook book;
    EXPECT_TRUE(book.top_levels(Side::Buy, 5).empty());
    book.add_limit(1, Side::Buy, 100, 5);
    EXPECT_TRUE(book.top_levels(Side::Buy, 0).empty());
}

TEST(OrderBook, DepthReflectsPartialFillsAndCancels) {
    OrderBook book;
    book.add_limit(1, Side::Sell, 100, 10);
    book.add_limit(2, Side::Sell, 100, 5);
    book.add_limit(3, Side::Buy, 100, 12);

    auto asks = book.top_levels(Side::Sell, 5);
    ASSERT_EQ(asks.size(), 1u);
    EXPECT_EQ(asks[0].price, 100);
    EXPECT_EQ(asks[0].quantity, 3u);

    book.cancel(2);
    EXPECT_TRUE(book.top_levels(Side::Sell, 5).empty());
}

TEST(OrderBook, TradesReceiveStrictlyIncreasingSequenceNumbers) {
    OrderBook book;
    EXPECT_EQ(book.last_trade_seq(), 0u);

    book.add_limit(1, Side::Sell, 100, 5);
    book.add_limit(2, Side::Sell, 100, 5);
    book.add_limit(3, Side::Sell, 101, 5);

    auto t1 = book.add_limit(4, Side::Buy, 101, 12);
    ASSERT_EQ(t1.size(), 3u);
    EXPECT_EQ(t1[0].seq, 1u);
    EXPECT_EQ(t1[1].seq, 2u);
    EXPECT_EQ(t1[2].seq, 3u);
    EXPECT_EQ(book.last_trade_seq(), 3u);

    auto t2 = book.add_market(5, Side::Buy, 3);
    ASSERT_EQ(t2.size(), 1u);
    EXPECT_EQ(t2[0].seq, 4u);
    EXPECT_EQ(book.last_trade_seq(), 4u);
}

TEST(OrderBook, NonMatchingOrdersAndCancelsDoNotAdvanceTradeSequence) {
    OrderBook book;
    book.add_limit(1, Side::Buy, 99, 10);
    book.add_limit(2, Side::Sell, 101, 10);
    book.cancel(1);
    book.add_market(3, Side::Sell, 5);  // empty bid side -> no trade
    EXPECT_EQ(book.last_trade_seq(), 0u);

    auto trades = book.add_limit(4, Side::Buy, 101, 5);
    ASSERT_EQ(trades.size(), 1u);
    EXPECT_EQ(trades[0].seq, 1u);
}

TEST(OrderBook, EachOrderBookHasIndependentSequenceCounter) {
    OrderBook book_a;
    OrderBook book_b;

    book_a.add_limit(1, Side::Sell, 100, 5);
    auto ta = book_a.add_limit(2, Side::Buy, 100, 5);

    book_b.add_limit(1, Side::Sell, 200, 5);
    auto tb = book_b.add_limit(2, Side::Buy, 200, 5);

    ASSERT_EQ(ta.size(), 1u);
    ASSERT_EQ(tb.size(), 1u);
    EXPECT_EQ(ta[0].seq, 1u);
    EXPECT_EQ(tb[0].seq, 1u);
}

TEST(OrderBook, ReusableTradeBufferClearsPreviousTrades) {
    OrderBook book;
    std::vector<Trade> buf;
    buf.reserve(8);

    book.add_limit(1, Side::Sell, 100, 10, buf);
    EXPECT_TRUE(buf.empty());

    book.add_limit(2, Side::Buy, 100, 4, buf);
    ASSERT_EQ(buf.size(), 1u);
    EXPECT_EQ(buf[0].quantity, 4u);

    book.add_market(3, Side::Buy, 6, buf);
    ASSERT_EQ(buf.size(), 1u);  // previous trade cleared, not appended
    EXPECT_EQ(buf[0].quantity, 6u);
    EXPECT_EQ(book.order_count(), 0u);
}
