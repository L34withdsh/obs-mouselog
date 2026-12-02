#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>

namespace ml {

/* Single-producer / single-consumer lock-free ring. Capacity must be a power of two. */
template<typename T, size_t Capacity> class SpscRing {
	static_assert(Capacity > 0 && (Capacity & (Capacity - 1)) == 0, "capacity must be a power of two");

public:
	bool Push(const T &value)
	{
		const uint64_t head = head_.load(std::memory_order_relaxed);
		const uint64_t tail = tail_.load(std::memory_order_acquire);
		if (head - tail >= Capacity)
			return false;

		buffer_[head & (Capacity - 1)] = value;
		head_.store(head + 1, std::memory_order_release);
		return true;
	}

	size_t Pop(T *out, size_t max_count)
	{
		uint64_t tail = tail_.load(std::memory_order_relaxed);
		const uint64_t head = head_.load(std::memory_order_acquire);
		if (head <= tail)
			return 0;

		size_t count = (size_t)(head - tail);
		if (count > max_count)
			count = max_count;

		for (size_t i = 0; i < count; ++i)
			out[i] = buffer_[(tail + i) & (Capacity - 1)];

		tail_.store(tail + count, std::memory_order_release);
		return count;
	}

private:
	T buffer_[Capacity]{};
	alignas(64) std::atomic<uint64_t> head_{0};
	alignas(64) std::atomic<uint64_t> tail_{0};
};

} // namespace ml
