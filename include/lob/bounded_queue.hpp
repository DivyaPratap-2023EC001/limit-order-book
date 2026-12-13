#pragma once

#include <algorithm>
#include <condition_variable>
#include <cstddef>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <utility>
#include <vector>

namespace lob {

template <typename T>
class BoundedQueue {
public:
    explicit BoundedQueue(std::size_t capacity)
        : buf_(capacity), capacity_(capacity) {
        if (capacity == 0) {
            throw std::invalid_argument("BoundedQueue capacity must be > 0");
        }
    }

    BoundedQueue(const BoundedQueue&) = delete;
    BoundedQueue& operator=(const BoundedQueue&) = delete;

    // Blocks while full. Returns false if the queue has been closed.
    bool push(T item) {
        std::unique_lock<std::mutex> lock(mu_);
        not_full_.wait(lock, [this] { return count_ < capacity_ || closed_; });
        if (closed_) {
            return false;
        }
        buf_[tail_].emplace(std::move(item));
        tail_ = (tail_ + 1) % capacity_;
        ++count_;
        lock.unlock();
        not_empty_.notify_one();
        return true;
    }

    // Blocks while empty. Returns false only when closed AND drained.
    bool pop(T& out) {
        std::unique_lock<std::mutex> lock(mu_);
        not_empty_.wait(lock, [this] { return count_ > 0 || closed_; });
        if (count_ == 0) {
            return false;
        }
        out = std::move(*buf_[head_]);
        buf_[head_].reset();
        head_ = (head_ + 1) % capacity_;
        --count_;
        lock.unlock();
        not_full_.notify_one();
        return true;
    }

    // Drains up to `max_items` under a single lock acquisition.
    // Returns 0 only when closed AND drained.
    std::size_t pop_batch(std::vector<T>& out, std::size_t max_items) {
        std::unique_lock<std::mutex> lock(mu_);
        not_empty_.wait(lock, [this] { return count_ > 0 || closed_; });
        if (count_ == 0) {
            return 0;
        }
        out.clear();
        const std::size_t n = std::min(count_, max_items);
        for (std::size_t i = 0; i < n; ++i) {
            out.push_back(std::move(*buf_[head_]));
            buf_[head_].reset();
            head_ = (head_ + 1) % capacity_;
            --count_;
        }
        lock.unlock();
        if (n == 1) {
            not_full_.notify_one();
        } else {
            not_full_.notify_all();
        }
        return n;
    }

    void close() {
        {
            std::lock_guard<std::mutex> lock(mu_);
            closed_ = true;
        }
        not_empty_.notify_all();
        not_full_.notify_all();
    }

    std::size_t size() const {
        std::lock_guard<std::mutex> lock(mu_);
        return count_;
    }

    std::size_t capacity() const noexcept { return capacity_; }

private:
    mutable std::mutex           mu_;
    std::condition_variable      not_empty_;
    std::condition_variable      not_full_;
    std::vector<std::optional<T>> buf_;
    std::size_t                  capacity_{0};
    std::size_t                  head_{0};
    std::size_t                  tail_{0};
    std::size_t                  count_{0};
    bool                         closed_{false};
};

}  // namespace lob
